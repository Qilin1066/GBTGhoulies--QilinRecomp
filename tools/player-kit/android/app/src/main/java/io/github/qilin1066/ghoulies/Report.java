package io.github.qilin1066.ghoulies;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.os.Build;
import java.io.File;
import java.io.IOException;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

// How the game last ended, and the troubleshooting log: everything a report needs in one file.
final class Report {
    private static final int LOG_MOST = 2 << 20;  // of each log, its end

    private Report() {}

    // GameActivity's: what the game's main function returned, when it wasn't 0.
    static File startFailure(Context context) { return new File(context.getFilesDir(), "game-start-failed"); }

    // GameActivity's too: there while the game is played, not after it has closed as it should.
    static File playing(Context context) { return new File(context.getFilesDir(), "game-playing"); }

    static File previousLog(Context context) { return new File(LauncherActivity.gameLog(context).getPath() + ".previous"); }

    private static ApplicationExitInfo lastExit(Context context) {
        List<ApplicationExitInfo> exits = context.getSystemService(ActivityManager.class)
            .getHistoricalProcessExitReasons(context.getPackageName(), 0, 0);
        for (ApplicationExitInfo exit : exits)  // the newest first
            if (exit.getProcessName().endsWith(":game")) return exit;
        return null;
    }

    // Why the game ended, once for each time it ended by itself; null when the player closed it.
    static String unexpectedEnd(Context context, SharedPreferences seen) {
        File failed = startFailure(context);
        if (failed.isFile() && failed.delete())
            return context.getString(R.string.game_not_started) + "\n\n" + lastLines(LauncherActivity.gameLog(context), 6);
        ApplicationExitInfo exit = lastExit(context);
        if (exit == null || exit.getTimestamp() <= seen.getLong("exit-seen", 0)) return null;
        seen.edit().putLong("exit-seen", exit.getTimestamp()).apply();
        // Ended behind other apps, to make room for them, is what Android does with every app.
        boolean seenIt = exit.getImportance() <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE;
        switch (exit.getReason()) {
        case ApplicationExitInfo.REASON_SIGNALED:
            // Android ends what has files open on a card or drive as it goes.
            if (exit.getStatus() == 9 && playing(context).isFile() && discGone(context)) return context.getString(R.string.game_disc_gone);
            // How a device that doesn't tell the next one apart says it
            if (exit.getStatus() != 9 || !playing(context).isFile() || ActivityManager.isLowMemoryKillReportSupported()) return null;
            // falls through
        case ApplicationExitInfo.REASON_LOW_MEMORY:
            return !seenIt ? null : context.getString(R.string.game_no_memory);
        case ApplicationExitInfo.REASON_CRASH:
        case ApplicationExitInfo.REASON_CRASH_NATIVE:
        case ApplicationExitInfo.REASON_ANR:
        case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE:
            return context.getString(R.string.game_crashed);
        case ApplicationExitInfo.REASON_EXIT_SELF:  // the runtime's own stops
            if (exit.getStatus() == 0) return null;
            return context.getString(R.string.game_crashed) + "\n\n" + lastLines(LauncherActivity.gameLog(context), 6);
        default:
            return null;
        }
    }

    private static boolean discGone(Context context) {
        DeviceBuild.State state = DeviceBuild.state(context);
        return state == DeviceBuild.State.CARD_OUT || state == DeviceBuild.State.IMAGE_GONE;
    }

    private static byte[] end(File file, int most) {
        try (RandomAccessFile input = new RandomAccessFile(file, "r")) {
            long skipped = Math.max(0, input.length() - most);
            input.seek(skipped);
            byte[] bytes = new byte[(int) (input.length() - skipped)];
            input.readFully(bytes);
            return bytes;
        } catch (IOException e) {
            return new byte[0];
        }
    }

    private static String lastLines(File file, int count) {
        String[] lines = new String(end(file, 8192), StandardCharsets.UTF_8).trim().split("\\R");
        StringBuilder text = new StringBuilder();
        for (int i = Math.max(0, lines.length - count); i < lines.length; ++i) text.append(lines[i]).append('\n');
        return text.toString().trim();
    }

    // Vulkan's version as "1.3", from the feature the device's maker declares; "" for none.
    static String vulkan(Context context) {
        for (FeatureInfo feature : context.getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(feature.name))
                return (feature.version >> 22) + "." + (feature.version >> 12 & 0x3FF);
        return "";
    }

    static void write(Context context, OutputStream to) throws IOException {
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        context.getSystemService(ActivityManager.class).getMemoryInfo(memory);
        StringBuilder text = new StringBuilder();
        text.append(context.getString(R.string.app_name)).append(' ').append(BuildConfig.VERSION_NAME).append('\n');
        text.append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(" (").append(Build.SOC_MANUFACTURER).append(' ')
            .append(Build.SOC_MODEL).append("), Android ").append(Build.VERSION.RELEASE).append(", Vulkan ")
            .append(vulkan(context)).append('\n');
        text.append("Memory: ").append(memory.totalMem >> 20).append(" MB, ").append(memory.availMem >> 20).append(" MB free; storage: ")
            .append(DeviceBuild.freeBytes(context, context.getFilesDir()) >> 20).append(" MB free\n");
        text.append("Game: ").append(DeviceBuild.state(context)).append('\n');
        if (PlayedImage.of(LauncherActivity.gameFolder(context)) != null) text.append("The disc is read from its image\n");
        ApplicationExitInfo exit = lastExit(context);
        if (exit != null) text.append("The game's last end: ").append(exit).append('\n');
        to.write(text.toString().getBytes(StandardCharsets.UTF_8));
        section(to, "The build", DeviceBuild.log(context));
        section(to, "The game", LauncherActivity.gameLog(context));
        section(to, "The game, the time before", previousLog(context));
        section(to, "The settings", new File(Saves.dataFolder(context), context.getString(R.string.qilin_game) + ".ini"));
    }

    private static void section(OutputStream to, String name, File file) throws IOException {
        if (!file.isFile()) return;
        to.write(("\n==== " + name + " (" + Files.getLastModifiedTime(file.toPath()) + ")\n").getBytes(StandardCharsets.UTF_8));
        to.write(end(file, LOG_MOST));
        to.write('\n');
    }
}
