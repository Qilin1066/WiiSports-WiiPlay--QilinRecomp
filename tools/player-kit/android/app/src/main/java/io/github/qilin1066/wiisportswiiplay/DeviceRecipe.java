package io.github.qilin1066.wiisportswiiplay;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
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

    // The games this app builds, as games.sh's game_details has them: the game's name, its title,
    // the build `qilin identify --build` is asked for, and its lift's file count. The app is one
    // for all of them (build-android-apk.sh): a disc is identified as one when it is copied in.
    private static final Build[] BUILDS = {
        new Build("wiisports", "Wii Sports", "Wii Sports (USA)", "32"),
        new Build("wiiplay", "Wii Play", "Wii Play (USA)", "32"),
        new Build("wiisportsresort", "Wii Sports Resort", "Wii Sports Resort (USA)", "64"),
    };
    // The copied disc's game, written beside it (in its folder) when it is identified.
    private static final String GAME_FILE = ".qilin-game";

    private static Build find(String game) {
        for (Build build : BUILDS) if (build.game.equals(game)) return build;
        return null;
    }

    // The copied disc's game ("" until one is identified); a personal APK built on a PC is its own game's.
    static String game(Context context) {
        if (!DeviceBuild.installed(context)) return context.getString(R.string.qilin_game);
        try {
            String game = new String(Files.readAllBytes(new File(LauncherActivity.discRoot(context), GAME_FILE).toPath()),
                StandardCharsets.UTF_8).trim();
            return find(game) != null ? game : "";
        } catch (IOException e) {
            return "";
        }
    }

    // The copied disc's game's title, or null.
    static String name(Context context) {
        Build build = find(game(context));
        return build != null ? build.name : null;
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

    private static Build chosen(Context context) {
        Build build = find(game(context));
        if (build == null) throw new IllegalStateException("No on-device recipe for this game.");
        return build;
    }

    static File input(Context context) { return LauncherActivity.gameFolder(context); }
    static File identityFile(Context context) { return new File(input(context), "sys/main.dol"); }
    static List<String> compilerFlags() { return List.of(); }

    // Which game the extracted disc is, as the desktop launcher tells (each game's `qilin identify
    // --build`, the first that takes it), written into the folder `into` (the copied disc's): an
    // IOException with what the disc check says when it is none of them.
    static void identify(Context context, Path work, File disc, File into) throws IOException, InterruptedException {
        Path answer = work.resolve("identify.json");
        List<String> reasons = new ArrayList<>();
        for (Build build : BUILDS) {
            int code = DeviceBuild.start(context, work, "Disc check: " + build.name, List.of(
                DeviceBuild.tool(context, "qilin_lift").getPath(), "identify", disc.getPath(), "--json", "--build", build.title),
                answer.toFile());
            String text = new String(Files.readAllBytes(answer), StandardCharsets.UTF_8);
            Files.deleteIfExists(answer);
            DeviceBuild.appendLog(context, text);
            if (code == 0) {
                Files.write(new File(into, GAME_FILE).toPath(), build.game.getBytes(StandardCharsets.UTF_8));
                return;
            }
            try {
                reasons.add(new JSONObject(text).optString("message", "This is not a supported disc."));
            } catch (JSONException e) {
                reasons.add("The disc check could not read the folder (" + code + "). See the troubleshooting log.");
            }
        }
        throw new IOException(String.join(" / ", new LinkedHashSet<>(reasons)));
    }

    static void generate(Context context, File disc, Path kit, Path stage, Path output)
            throws IOException, InterruptedException {
        Build build = chosen(context);
        DeviceBuild.run(context, stage, "Game recompiler", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "lift", new File(disc, "sys/main.dol").getPath(), "-o", output.toString(), "--plans",
            kit.resolve("plans").toString(), "--files", build.files));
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
        DeviceBuild.run(context, stage, "Self-test recompiler", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "lift", program.toString(), "-o", output.toString(), "--files", "2"));
    }
}
