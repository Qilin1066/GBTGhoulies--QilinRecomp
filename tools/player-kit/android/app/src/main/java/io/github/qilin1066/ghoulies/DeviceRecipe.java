package io.github.qilin1066.ghoulies;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.file.Path;
import java.util.List;
import org.json.JSONException;
import org.json.JSONObject;

final class DeviceRecipe {
    private static final String CHECK = "Disc check";

    private DeviceRecipe() {}

    static File input(Context context) { return LauncherActivity.gameFolder(context); }
    static File identityFile(Context context) { return new File(input(context), "default.xbe"); }
    static List<String> compilerFlags() { return List.of(); }

    static void checkDisc(Context context, Path work, File disc) throws IOException, InterruptedException {
        try {
            DeviceBuild.runAgain(context, work, CHECK, List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
                "identify", disc.getPath(), "--json", "--build", "Grabbed by the Ghoulies"), () -> {});
        } catch (IOException e) {
            String said = answer(context);
            throw said.isEmpty() ? e : new IOException(said, e);
        }
    }

    // What the check said of the disc (another game, a part of it missing): the
    // message of its JSON answer, the log's last; empty when it gave none.
    private static String answer(Context context) throws IOException {
        List<String> lines = DeviceBuild.readLog(context);
        for (int i = lines.size() - 1; i >= 0 && !lines.get(i).equals(CHECK); --i) {  // (not an earlier check's)
            if (!lines.get(i).startsWith("{")) continue;
            try {
                return new JSONObject(lines.get(i)).optString("message");
            } catch (JSONException e) {
                return "";
            }
        }
        return "";
    }

    static void generate(Context context, File disc, Path kit, Path stage, Path output)
            throws IOException, InterruptedException {
        DeviceBuild.runAgain(context, stage, "Game recompiler", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "lift", new File(disc, "default.xbe").getPath(), "--out", output.toString()), () -> DeviceBuild.emptyFolder(output));
    }
}
