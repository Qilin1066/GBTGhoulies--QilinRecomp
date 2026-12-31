#!/usr/bin/env python3
"""The Android app checked without Gradle: every text in every language, the resources and
manifest (aapt2), the Java (javac), and the disc image reader, the on-screen controls' places,
the reading of Android's error messages, the files of other apps and the app's own build
(android_build_test.py) run on made-up images, screens and failures.

Needs an Android SDK with a platform and build tools (ANDROID_HOME), a JDK (JAVA_HOME or
javac on the PATH) and SDL's sources (--sdl): what of these is missing is said, and with
nothing left to compile the result is 77, a skipped test."""
import argparse, os, re, shutil, struct, subprocess, sys, tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
APP = ROOT / "tools/player-kit/android/app"
MAIN = APP / "src/main"
PACKAGE = "io.github.qilin1066.ghoulies"
FORMAT = re.compile(r"%(?:\d+\$)?[-+ 0,#]*\d*(?:\.\d+)?[a-zA-Z%]")

DISC_TEST = """package io.github.qilin1066.ghoulies;
import java.io.*; import java.nio.channels.FileChannel; import java.nio.file.*; import java.util.*;
public final class XboxDiscCheck {
    public static void main(String[] args) throws Exception {
        for (String image : args) {
            StringBuilder said = new StringBuilder(new File(image).getName()).append(':');
            try (FileChannel file = FileChannel.open(Paths.get(image))) {
                XboxDisc disc = new XboxDisc(file);
                List<String> lines = new ArrayList<>();
                for (DiscSource.Entry entry : disc.entries()) {
                    long sum = 0;
                    if (!entry.folder) try (InputStream input = disc.open(entry)) {
                        byte[] some = new byte[1000];
                        for (int n; (n = input.read(some)) != -1;) for (int i = 0; i < n; ++i) sum += some[i] & 0xFF;
                    }
                    lines.add(entry.path + (entry.folder ? "/" : "=" + entry.size + "," + sum));
                }
                Collections.sort(lines);
                said.append(String.join(" ", lines));
            } catch (XboxDisc.BadImage e) {
                said.append(e.notADisc ? "NOT A DISC" : "DAMAGED");
            }
            System.out.println(said);
        }
    }
}
"""

LAYOUT_TEST = """package io.github.qilin1066.ghoulies;
public final class TouchLayoutCheck {
    static void check(boolean good, String what) { if (!good) { System.out.println("WRONG: " + what); System.exit(1); } }
    public static void main(String[] args) {
        // Width, height, density: phones, a 4:3 tablet, an unfolded phone, halves of split screens, a tiny window.
        float[][] screens = { { 2400, 1080, 2.75f }, { 1280, 720, 2 }, { 2048, 1536, 2 }, { 2176, 1812, 2.6f },
            { 1080, 1100, 2.75f }, { 1180, 1080, 2.75f }, { 600, 300, 2 } };
        for (int size : new int[] { 50, 100 }) for (float[] screen : screens) {
            TouchLayout layout = new TouchLayout();
            layout.size = size;
            String at = (int) screen[0] + "x" + (int) screen[1] + " at " + size;
            float[][] places = layout.place(screen[0], screen[1], 80, 0, 0, 20, screen[2]);
            for (int i = 0; i < places.length; ++i) {
                float[] a = places[i];
                check(a[2] > 0 && a[0] - a[2] >= 79.9f && a[0] + a[2] <= screen[0] + 0.1f && a[1] - a[2] >= -0.1f &&
                    a[1] + a[2] <= screen[1] - 19.9f, at + ": " + i + " is outside");
                for (int j = 0; j < i; ++j)
                    check(Math.hypot(a[0] - places[j][0], a[1] - places[j][1]) >= a[2] + places[j][2] - 0.1f, at + ": " + i + " is over " + j);
            }
        }
        TouchLayout layout = new TouchLayout();
        layout.size = 130;
        layout.opacity = 20;
        layout.buzz = false;
        layout.floating = true;
        layout.spots[TouchLayout.A].x = 0.25f;
        layout.spots[TouchLayout.A].y = 1;
        layout.spots[TouchLayout.A].size = 150;
        layout.spots[TouchLayout.WHITE].off = true;
        TouchLayout again = TouchLayout.parse(layout.format());
        check(again.format().equals(layout.format()) && again.spots[TouchLayout.WHITE].off && again.floating && !again.buzz, "kept and read");
        float[] a = again.place(1000, 500, 0, 0, 0, 0, 1)[TouchLayout.A];
        check(Math.abs(a[0] - 250) < 0.1f && Math.abs(a[1] + a[2] - 500) < 0.1f, "a moved one's place");
        TouchLayout bad = TouchLayout.parse("all 9999 x 1 1\\na 7 NaN 5 0\\nnonsense\\nb 0.5 0.5 9999 0");
        check(bad.size == 200 && bad.spots[TouchLayout.A].x == -1 && bad.spots[TouchLayout.A].size == 50 &&
            bad.spots[TouchLayout.B].size == 200, "a damaged file");
        System.out.println("On-screen controls: inside the screen and clear of each other on " + screens.length + " screens");
    }
}
"""

TROUBLE_TEST = """package io.github.qilin1066.ghoulies;
import java.io.*;
public final class TroubleCheck {
    static void check(Throwable error, Trouble want) {
        if (Trouble.of(error) != want) { System.out.println("WRONG: " + error + " is " + Trouble.of(error) + ", not " + want); System.exit(1); }
    }
    public static void main(String[] args) {
        IOException full = new IOException("write failed: ENOSPC (No space left on device)"), gone = new IOException("read failed: EIO (I/O error)");
        check(full, Trouble.ROOM);
        check(new RuntimeException("wrapped", full), Trouble.ROOM);
        check(gone, Trouble.GONE);
        check(new IOException("Transport endpoint is not connected"), Trouble.GONE);
        // What names the file already isn't replaced by the general words.
        check(new Trouble.Told("Android can't read demand/a.bin.", gone), Trouble.NONE);
        check(new FileNotFoundException("open failed: ENOENT (No such file or directory)"), Trouble.NONE);
        check(new NullPointerException(), Trouble.NONE);
        System.out.println("Failures: a full storage and a lost one told apart");
    }
}
"""

OUTSIDE_TEST = """package io.github.qilin1066.ghoulies;
import java.io.*; import java.util.*; import java.util.concurrent.*;
public final class OutsideCheck {
    static void check(boolean good, String what) { if (!good) { System.out.println("WRONG: " + what); System.exit(1); } }
    static final class Source extends ByteArrayInputStream {
        final CountDownLatch asked = new CountDownLatch(1), answers = new CountDownLatch(1), closed = new CountDownLatch(1);
        final boolean hangs;
        Source(boolean hangs) { super(new byte[] { 1, 2, 3 }); this.hangs = hangs; }
        @Override public int read(byte[] into, int offset, int length) {
            asked.countDown();
            while (hangs && answers.getCount() != 0) try { answers.await(); } catch (InterruptedException deaf) {}
            return super.read(into, offset, length);
        }
        @Override public void close() { closed.countDown(); }
    }
    // What a document holds after "new" was written over it: `fails` says where that goes wrong ("make", "write"),
    // `stops` that it is stopped while the other app doesn't answer. A null `held` can't be read.
    static String over(String held, String fails, boolean stops) throws Exception {
        File before = File.createTempFile("before", ""), whole = File.createTempFile("whole", "");
        String[] document = { held == null ? "?" : held };
        CountDownLatch asked = new CountDownLatch(1), answers = new CountDownLatch(1);
        int[] opened = new int[1];
        Thread work = new Thread(() -> {
            try (Outside outside = new Outside()) {
                outside.replace(before, whole, () -> {
                    if (fails.equals("make")) throw new IOException("no saves");
                    java.nio.file.Files.write(whole.toPath(), "new".getBytes());
                }, () -> {
                    if (held == null) throw new FileNotFoundException("write only");
                    return new ByteArrayInputStream(held.getBytes());
                }, () -> {
                    boolean first = opened[0]++ == 0;
                    document[0] = "";
                    return new OutputStream() {
                        @Override public void write(int one) { document[0] += (char) one; }
                        @Override public void write(byte[] from, int offset, int length) throws IOException {
                            asked.countDown();
                            while (first && stops && answers.getCount() != 0) try { answers.await(); } catch (InterruptedException deaf) {}
                            boolean half = first && fails.equals("write");
                            document[0] += new String(from, offset, half ? 2 : length);
                            if (half) throw new IOException("write failed: EIO (I/O error)");
                        }
                    };
                }, () -> document[0] = "deleted");
                if (!fails.isEmpty() || stops) document[0] = "a failure isn't told";
            } catch (IOException told) {}
        });
        work.start();
        if (stops) {
            check(asked.await(5, TimeUnit.SECONDS), "not written");
            work.interrupt();
        }
        work.join(5000);
        check(!work.isAlive(), "a backup that is stopped waits for an app that doesn't answer");
        answers.countDown();
        for (int k = 0; k < 500 && before.exists(); ++k) Thread.sleep(10);  // (the last thing done)
        check(!before.exists() && !whole.exists(), "the copies stay");
        return document[0];
    }
    public static void main(String[] args) throws Exception {
        Source good = new Source(false);
        try (Outside outside = new Outside(); InputStream input = outside.input(() -> good)) {
            byte[] some = new byte[8];
            check(input.read(some) == 3 && some[2] == 3 && input.read(some) == -1, "what is read");
            try {
                outside.ask(() -> { throw new FileNotFoundException("gone"); });
                check(false, "a failure isn't told");
            } catch (FileNotFoundException told) {}
        }
        check(good.closed.await(5, TimeUnit.SECONDS), "a file stays open");

        Source deaf = new Source(true);
        Thread work = new Thread(() -> {
            try (Outside outside = new Outside(); InputStream input = outside.input(() -> deaf)) {
                input.read(new byte[8]);
            } catch (IOException stopped) {}
        });
        work.start();
        check(deaf.asked.await(5, TimeUnit.SECONDS), "not read");
        work.interrupt();
        work.join(5000);
        check(!work.isAlive(), "stopped work waits for an app that doesn't answer");
        check(deaf.closed.getCount() == 1, "closed under a read");
        deaf.answers.countDown();
        check(deaf.closed.await(5, TimeUnit.SECONDS), "stopped work leaves a file open");

        // A backup over one the player has, over a new document, and over one that can't be read.
        check(over("old", "", false).equals("new"), "a backup written over another");
        check(over("", "", false).equals("new"), "a new backup");
        check(over("old", "write", false).equals("old"), "a failed write loses the backup before");
        check(over("old", "make", false).equals("old"), "a backup that can't be made loses the one before");
        check(over("", "write", false).equals("deleted"), "a failed write leaves half a new file");
        check(over("", "make", false).equals("deleted"), "a backup that can't be made leaves an empty file");
        check(over(null, "write", false).equals("ne"), "a document that can't be read is touched again");
        check(over("old", "", true).equals("old"), "a stopped write loses the backup before");
        System.out.println("Files of other apps: work that is stopped doesn't wait for one that hangs");
    }
}
"""


def texts(folder: Path) -> dict:
    found = {}
    for file in sorted(folder.glob("*.xml")):
        for item in ET.parse(file).getroot():
            if item.tag in ("string", "string-array", "plurals"):
                values = [item.text or ""] if item.tag == "string" else [part.text or "" for part in item]
                found[item.tag + " " + item.get("name")] = values
    return found


def check_texts() -> list:
    """A text missing from a language is shown in English, and one whose %1$d differs crashes the app."""
    errors = []
    english = texts(MAIN / "res/values")
    for folder in sorted((MAIN / "res").glob("values-*")):
        if folder.name == "values-night":
            continue
        other = texts(folder)
        errors += [f"{folder.name}: no {name}" for name in english if name not in other]
        errors += [f"{folder.name}: {name} isn't in values" for name in other if name not in english]
        for name, values in english.items():
            want = sorted(FORMAT.findall(values[-1]))
            for value in other.get(name, []):
                if sorted(FORMAT.findall(value)) != want:
                    errors.append(f"{folder.name}: {name} has other values in it than the English: {value}")
            if name.startswith("string-array") and len(other.get(name, values)) != len(values):
                errors.append(f"{folder.name}: {name} has {len(other[name])} entries, not {len(values)}")
    return errors


def entry(name: bytes, sector: int, size: int, folder: bool, left: int = 0, right: int = 0) -> bytes:
    data = struct.pack("<HHIIBB", left, right, sector, size, 0x10 if folder else 0x80, len(name)) + name
    return data + b"\xff" * (-len(data) % 4)


def disc_images(folder: Path) -> dict:
    """An image as the game's partition alone, one with the whole disc's layout, and bad ones."""
    sub = entry(b"inner.bin", 36, 3000, False)
    first = entry(b"default.xbe", 34, 5, False)
    first = entry(b"default.xbe", 34, 5, False, right=len(first) // 4)
    root = first + entry(b"Bundles", 35, 2048, True)
    image = bytearray(40 * 2048)
    magic = b"MICROSOFT*XBOX*MEDIA"
    image[32 * 2048:32 * 2048 + 28] = magic + struct.pack("<II", 33, 2048)
    image[33 * 2048 - 20:33 * 2048] = magic
    image[33 * 2048:34 * 2048] = root.ljust(2048, b"\xff")
    image[34 * 2048:34 * 2048 + 5] = bytes([1, 2, 3, 4, 5])
    image[35 * 2048:36 * 2048] = sub.ljust(2048, b"\xff")
    image[36 * 2048:36 * 2048 + 3000] = b"\x02" * 3000
    looping = bytearray(image)
    struct.pack_into("<I", looping, 35 * 2048 + 4, 33)      # the inner file is a folder: the root again
    looping[35 * 2048 + 12] = 0x10
    good = "Bundles/ Bundles/inner.bin=3000,6000 default.xbe=5,15"
    wanted = {}
    for name, data, said in (("game", image, good), ("short", image[:37 * 2048], "DAMAGED"), ("loop", looping, "DAMAGED"),
                             ("other", bytes(40 * 2048), "NOT A DISC"), ("empty", b"", "NOT A DISC")):
        (folder / name).write_bytes(data)
        wanted[name] = said
    with open(folder / "whole", "wb") as whole:             # a sparse file: 34 MB to its partition
        whole.seek(0x02080000)
        whole.write(image)
    wanted["whole"] = good
    return wanted


def newest(folder: Path, tool: str):
    found = [p for p in folder.glob("*/" + tool) if p.is_file()]
    return max(found, key=lambda p: [int(n) for n in re.findall(r"\d+", p.parent.name)], default=None)


def program(name: str):
    home = os.environ.get("JAVA_HOME")
    return (shutil.which(name, path=str(Path(home) / "bin")) if home else None) or shutil.which(name)


FOCUS_TEST = r'''package io.github.qilin1066.ghoulies;

public final class FocusCheck {
    private static void check(boolean is, String what) { if (!is) throw new AssertionError(what); }

    public static void main(String[] args) {
        Focus focus = new Focus();
        check(!focus.input(), "in front: nothing to tell");
        focus.system(false);
        check(focus.input(), "touched under another window's focus: the game is told");
        check(!focus.input(), "told once");
        focus.system(false);
        check(focus.input(), "and again when another window takes the focus again");
        focus.system(false);
        focus.system(true);
        check(!focus.input(), "the system gave it back itself");
        System.out.println("Focus: a touch or a press puts the game in front again");
    }
}
'''


def runs(tool) -> bool:
    """The SDK's tools are x86-64 programs: a Linux on ARM64 has them and can't start them."""
    try:
        return run(tool, "version").returncode == 0
    except OSError:
        return False


def java_version(javac: str) -> int:
    said = run(javac, "-version")
    number = re.search(r"javac (?:1\.)?(\d+)", said.stdout + said.stderr)
    return int(number.group(1)) if number else 0


def run(*command) -> subprocess.CompletedProcess:
    return subprocess.run([str(part) for part in command], capture_output=True, text=True, encoding="utf-8", errors="replace")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdl", type=Path, help="SDL's source folder (its android-project holds SDLActivity)")
    parser.add_argument("--require", action="store_true", help="fail where something is missing (CI)")
    options = parser.parse_args()
    errors = check_texts()
    print("\n".join(errors) or "Texts: every language has them all")
    skipped = []
    sdk = Path(os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or "no-sdk")
    platform = re.search(r"compileSdk (\d+)", (APP / "build.gradle").read_text(encoding="utf-8")).group(1)
    android = sdk / f"platforms/android-{platform}/android.jar"
    aapt2 = newest(sdk / "build-tools", "aapt2.exe" if os.name == "nt" else "aapt2")
    if aapt2 and not runs(aapt2):
        aapt2 = None
    javac, java = program("javac"), program("java")
    if javac and java_version(javac) < 17:  # what the app is built with
        javac = None
    with tempfile.TemporaryDirectory(prefix="qilin-android-") as temporary:
        work = Path(temporary)
        generated = work / "generated"
        generated.mkdir()
        java_files = MAIN / "java"
        if not javac or not java:
            skipped.append("no JDK 17 or later: the Java isn't compiled")
        else:
            package = java_files / PACKAGE.replace(".", "/")
            (generated / "XboxDiscCheck.java").write_text(DISC_TEST, encoding="utf-8")
            built = run(javac, "-encoding", "UTF-8", "-d", work / "disc", package / "DiscSource.java",
                        package / "XboxDisc.java", generated / "XboxDiscCheck.java")
            images = work / "images"
            images.mkdir()
            wanted = disc_images(images)
            said = run(java, "-cp", work / "disc", PACKAGE + ".XboxDiscCheck", *(images / name for name in wanted)) \
                if built.returncode == 0 else built
            got = dict(line.split(":", 1) for line in said.stdout.splitlines() if ":" in line)
            if said.returncode != 0:
                errors.append("XboxDisc: " + said.stdout + said.stderr)
                print(errors[-1])
            for name, want in wanted.items():
                if said.returncode == 0 and got.get(name) != want:
                    errors.append(f"XboxDisc: the image '{name}' gave {got.get(name)}, not {want}")
                    print(errors[-1])
            if said.returncode == 0 and all(got.get(name) == want for name, want in wanted.items()):
                print(f"Disc images: {len(wanted)} read as they should be")
            (generated / "TouchLayoutCheck.java").write_text(LAYOUT_TEST, encoding="utf-8")
            built = run(javac, "-encoding", "UTF-8", "-d", work / "layout", package / "TouchLayout.java", generated / "TouchLayoutCheck.java")
            said = run(java, "-cp", work / "layout", PACKAGE + ".TouchLayoutCheck") if built.returncode == 0 else built
            print((said.stdout + said.stderr).strip())
            if said.returncode != 0:
                errors.append("TouchLayout: " + said.stdout + said.stderr)
            (generated / "TroubleCheck.java").write_text(TROUBLE_TEST, encoding="utf-8")
            built = run(javac, "-encoding", "UTF-8", "-d", work / "trouble", package / "Trouble.java", generated / "TroubleCheck.java")
            said = run(java, "-cp", work / "trouble", PACKAGE + ".TroubleCheck") if built.returncode == 0 else built
            print((said.stdout + said.stderr).strip())
            if said.returncode != 0:
                errors.append("Trouble: " + said.stdout + said.stderr)
            (generated / "FocusCheck.java").write_text(FOCUS_TEST, encoding="utf-8")
            built = run(javac, "-encoding", "UTF-8", "-d", work / "focus", package / "Focus.java", generated / "FocusCheck.java")
            said = run(java, "-cp", work / "focus", PACKAGE + ".FocusCheck") if built.returncode == 0 else built
            print((said.stdout + said.stderr).strip())
            if said.returncode != 0:
                errors.append("Focus: " + said.stdout + said.stderr)
            (generated / "OutsideCheck.java").write_text(OUTSIDE_TEST, encoding="utf-8")
            built = run(javac, "-encoding", "UTF-8", "-d", work / "outside", package / "DiscSource.java", package / "Outside.java", package / "Trouble.java",
                        generated / "OutsideCheck.java")
            said = run(java, "-cp", work / "outside", PACKAGE + ".OutsideCheck") if built.returncode == 0 else built
            print((said.stdout + said.stderr).strip())
            if said.returncode != 0:
                errors.append("Outside: " + said.stdout + said.stderr)
            said = run(sys.executable, Path(__file__).with_name("android_build_test.py"), "--javac", javac, "--java", java)
            print((said.stdout + said.stderr).strip())
            if said.returncode not in (0, 77):  # (77: no C compiler here)
                errors.append("DeviceBuild: " + said.stdout + said.stderr)
        if not android.is_file() or not aapt2:
            skipped.append(f"no Android SDK with platform {platform} that runs here (ANDROID_HOME): resources and app not compiled")
        else:
            values = generated / "res/values"
            values.mkdir(parents=True)
            gradle = (APP / "build.gradle").read_text(encoding="utf-8")
            named = re.findall(r"resValue 'string', '(\w+)', '([^']*)'", gradle)
            (values / "gradle.xml").write_text("<resources>" + "".join(
                f'<string name="{name}">{value}</string>' for name, value in named) + "</resources>", encoding="utf-8")
            manifest = (MAIN / "AndroidManifest.xml").read_text(encoding="utf-8").replace("${applicationId}", PACKAGE)
            (work / "AndroidManifest.xml").write_text(
                manifest.replace("<manifest ", f'<manifest package="{PACKAGE}" ', 1), encoding="utf-8")
            steps = [run(aapt2, "compile", "--dir", folder, "-o", work / name)
                     for folder, name in ((MAIN / "res", "app.zip"), (generated / "res", "gradle.zip"))]
            steps.append(run(aapt2, "link", "-I", android, "--manifest", work / "AndroidManifest.xml", "--java", generated,
                             "--min-sdk-version", "33", "--target-sdk-version", platform, "-o", work / "app.apk",
                             work / "app.zip", work / "gradle.zip"))
            failed = [step.stdout + step.stderr for step in steps if step.returncode]
            errors += failed
            print("\n".join(failed) or "Resources and manifest: compiled")
            sdl = options.sdl / "android-project/app/src/main/java" if options.sdl else None
            if not sdl or not sdl.is_dir():
                skipped.append("no SDL sources (--sdl): the app's Java isn't compiled")
            elif not failed and javac:
                (generated / "BuildConfig.java").write_text(
                    f'package {PACKAGE}; final class BuildConfig {{ static final boolean DEBUG = Boolean.parseBoolean("true"); '
                    'static final String VERSION_NAME = "check"; }', encoding="utf-8")
                sources = [*java_files.rglob("*.java"), *sdl.rglob("*.java"), generated / "BuildConfig.java",
                           generated / (PACKAGE.replace(".", "/") + "/R.java")]
                listing = work / "sources"
                listing.write_text("\n".join('"' + path.as_posix() + '"' for path in sources), encoding="utf-8")
                built = run(javac, "-encoding", "UTF-8", "-source", "8", "-target", "8", "-Xlint:-options", "-nowarn",
                            "-bootclasspath", os.pathsep.join([str(android), str(aapt2.with_name("core-lambda-stubs.jar"))]), "-d", work / "classes", f"@{listing}")
                if built.returncode:
                    errors.append(built.stdout + built.stderr)
                print(errors[-1] if built.returncode else f"Java: {len(sources)} files compiled")
    for reason in skipped:
        print("Skipped: " + reason)
    return 1 if errors or (options.require and skipped) else 77 if len(skipped) > 1 else 0


if __name__ == "__main__":
    sys.exit(main())
