package io.github.qilin1066.wiisportswiiplay;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Collections;
import java.util.Arrays;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import org.json.JSONException;
import org.json.JSONObject;

final class DeviceRecipe {
    private DeviceRecipe() {}

    private static final class Build {
        final String game, name, title, files;
        Build(String game, String name, String title, String files) {
            this.game = game;
            this.name = name;
            this.title = title;
            this.files = files;
        }
    }

    // The games this app builds, as games.sh's game_details has them: the game's name (its data
    // folder, files/qilin/<name>, its saves), its title, the build `qilin identify --build` is asked
    // for, and its lift's file count. The app is one for all of them (build-android-apk.sh): each
    // disc copied in is identified as one of them and kept as that game's, beside the others'.
    private static final Build[] BUILDS = {
        new Build("wiisports", "Wii Sports", "Wii Sports (USA)", "32"),
        new Build("wiiplay", "Wii Play", "Wii Play (USA)", "32"),
        new Build("wiisportsresort", "Wii Sports Resort", "Wii Sports Resort (USA)", "64"),
    };
    // The game an earlier version of this app, one game at a time, wrote in its disc copy's folder.
    private static final String GAME_FILE = ".qilin-game";

    private static Build find(String game) {
        for (Build build : BUILDS) if (build.game.equals(game)) return build;
        return null;
    }

    // The games this app holds, in the desktop launcher's order; a personal APK built on a PC is
    // its own game's only.
    static List<String> games(Context context) {
        if (!DeviceBuild.installed(context)) return Arrays.asList(context.getString(R.string.qilin_game));
        List<String> games = new ArrayList<>();
        for (Build build : BUILDS) games.add(build.game);
        return games;
    }

    static String title(Context context, String game) {
        Build build = find(game);
        return build != null ? build.name : context.getString(R.string.app_name);
    }

    // The game recorded in an earlier version's disc copy (folder), or null.
    static String recordedGame(File folder) {
        try {
            String game = new String(Files.readAllBytes(new File(folder, GAME_FILE).toPath()), StandardCharsets.UTF_8).trim();
            return find(game) != null ? game : null;
        } catch (IOException e) {
            return null;
        }
    }

    // That record, once the copy is that game's (DeviceBuild.adoptSingleGameInstall).
    static void forgetRecordedGame(File folder) throws IOException {
        Files.deleteIfExists(new File(folder, GAME_FILE).toPath());
    }

    // "Wii Sports, Wii Play or Wii Sports Resort".
    static String names() {
        StringBuilder text = new StringBuilder();
        for (int i = 0; i < BUILDS.length; ++i)
            text.append(i == 0 ? "" : i + 1 == BUILDS.length ? " or " : ", ").append(BUILDS[i].name);
        return text.toString();
    }

    // The game the self-test links with: the toolchain is the same for every game.
    static String selfTestGame() { return BUILDS[0].game; }

    private static Build chosen(String game) {
        Build build = find(game);
        if (build == null) throw new IllegalStateException("No on-device recipe for " + game + ".");
        return build;
    }

    static File input(Context context, String game) { return LauncherActivity.gameFolder(context, game); }
    static File identityFile(Context context, String game) { return new File(input(context, game), "sys/main.dol"); }
    static List<String> compilerFlags() { return Collections.emptyList(); }

    private static final class Answer {
        final int code;
        final String message;
        Answer(int code, String message) { this.code = code; this.message = message; }
    }

    // `qilin identify --build` on the extracted disc: its exit code (0 when it is that build) and its
    // message for the player (what the disc is and what's needed).
    private static Answer identify(Context context, Path work, File disc, Build build) throws IOException, InterruptedException {
        Path answer = work.resolve("identify.json");
        int code = DeviceBuild.start(context, work, "Disc check: " + build.name, Arrays.asList(
            DeviceBuild.tool(context, "qilin_lift").getPath(), "identify", disc.getPath(), "--json", "--build", build.title),
            answer.toFile());
        String text = new String(Files.readAllBytes(answer), StandardCharsets.UTF_8);
        Files.deleteIfExists(answer);
        DeviceBuild.appendLog(context, text);
        String message;
        try {
            message = new JSONObject(text).optString("message", "This is not a supported disc.");
        } catch (JSONException e) {
            message = "The disc check could not read the folder (" + code + "). See the troubleshooting log.";
        }
        return new Answer(code, message);
    }

    // Which game the extracted disc is, as the desktop launcher tells (each game's `qilin identify
    // --build`, the first that takes it): an IOException with what the disc check says when it is
    // none of them.
    static String gameOf(Context context, Path work, File disc) throws IOException, InterruptedException {
        List<String> reasons = new ArrayList<>();
        for (Build build : BUILDS) {
            Answer answer = identify(context, work, disc, build);
            if (answer.code == 0) return build.game;
            reasons.add(answer.message);
        }
        throw new IOException(String.join(" / ", new LinkedHashSet<>(reasons)));
    }

    // The game's own check of its disc copy, again at each build.
    static void checkDisc(Context context, String game, Path work, File disc) throws IOException, InterruptedException {
        Answer answer = identify(context, work, disc, chosen(game));
        if (answer.code != 0) throw new IOException(answer.message);
    }

    static void generate(Context context, String game, File disc, Path kit, Path stage, Path output)
            throws IOException, InterruptedException {
        Build build = chosen(game);
        DeviceBuild.runAgain(context, stage, "Game recompiler", Arrays.asList(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "lift", new File(disc, "sys/main.dol").getPath(), "-o", output.toString(), "--plans",
            kit.resolve("plans").toString(), "--files", build.files), output);
    }

    // DeviceBuild.selfTest's game: a main.dol of one function (li r3,0; blr), recompiled as a
    // build recompiles the game, into output.
    static void selfTest(Context context, Path stage, Path output) throws IOException, InterruptedException {
        ByteBuffer dol = ByteBuffer.allocate(0x120);  // big-endian, as the Wii's
        dol.putInt(0x00, 0x100);         // text section 0: its place in the file,
        dol.putInt(0x48, 0x80004000);    // its address
        dol.putInt(0x90, 0x20);          // and size
        dol.putInt(0xE0, 0x80004000);    // the entry point
        dol.putInt(0x100, 0x38600000);   // li r3,0
        dol.putInt(0x104, 0x4E800020);   // blr
        for (int at = 0x108; at < 0x120; at += 4) dol.putInt(at, 0x60000000);  // nop
        Path program = stage.resolve("main.dol");
        Files.write(program, dol.array());
        DeviceBuild.run(context, stage, "Self-test recompiler", Arrays.asList(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "lift", program.toString(), "-o", output.toString(), "--files", "2"));
    }
}
