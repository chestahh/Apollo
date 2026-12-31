"""Run Android's launch and update decisions against small substitutes for the Android UI."""

import subprocess
import tempfile
from pathlib import Path
from shutil import which
from unittest import skipUnless
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
JAVA = ROOT / "port/android/app/src/main/java/com/halo/decomp"


def method(owner, declaration):
    source = (JAVA / (owner + ".java")).read_text(encoding="utf-8")
    start = source.index("    " + declaration)
    return source[start:source.index("\n    }", start) + 6]


@skipUnless(which("javac") and which("java"), "needs JDK 17+")
def test_launch():
    launcher = method("LauncherActivity", "private void startGame(")
    new_launch = method("LauncherActivity", "protected void onNewIntent(")
    running = method("HaloActivity", "protected void onNewIntent(")
    updates = method("HaloActivity", "private void startUpdates(")
    stop = method("Updater", "void stop(")
    install = method("Updater", "private void install(")
    code = """
class LaunchTest {
    static class Intent {
        static final String ACTION_VIEW = "view";
        static final int FLAG_GRANT_READ_URI_PERMISSION = 1, FLAG_ACTIVITY_NEW_TASK = 2;
        java.util.Map<String, String> extras = new java.util.HashMap<>();
        String action;
        Intent(Object owner, Class<?> target) {}
        Intent(String action) { this.action = action; }
        String getAction() { return action; }
        String getStringExtra(String name) { return extras.get(name); }
        void putExtra(String name, String value) { extras.put(name, value); }
        void setDataAndType(String uri, String type) {}
        void addFlags(int flags) {}
    }
    static class Uri { static String parse(String s) { return s; } }
    static class UpdateProvider { static final String AUTHORITY = "app", APK = "game.apk"; }
    static class Activity {
        Intent intent, started;
        boolean finished;
        void startActivity(Intent game) { started = game; }
        void setIntent(Intent value) { intent = value; }
        Intent getIntent() { return intent; }
        void finish() { finished = true; }
        boolean isFinishing() { return finished; }
        boolean isDestroyed() { return false; }
        protected void onNewIntent(Intent value) {}
    }
    static class LauncherActivity extends Activity {
        int invites;
        void passOnInvite(Intent value) { if (Intent.ACTION_VIEW.equals(value.getAction())) invites++; }
""" + launcher + new_launch + """
    }
    static class Dialog { boolean dismissed; void dismiss() { dismissed = true; } }
    static class Updater {
        boolean started, stopped;
        Dialog dialog;
        void start(Activity activity) { started = true; }
""" + stop + install + """
    }
    static class HaloActivity extends Activity {
        final Updater updater = new Updater();
        boolean managed;
""" + running + updates + """
    }
    public static void main(String[] args) {
        Intent ordinary = new Intent("main"), launch = new Intent("main"), invite = new Intent("view");
        launch.putExtra("RECOMPLAUNCHER", "1");
        launch.putExtra("unrelated", "ignored");
        LauncherActivity direct = new LauncherActivity();
        direct.setIntent(launch);
        direct.startGame();
        assert direct.started.extras.equals(java.util.Map.of("RECOMPLAUNCHER", "1"));
        LauncherActivity picker = new LauncherActivity();
        picker.setIntent(ordinary);
        picker.onNewIntent(launch);
        picker.onNewIntent(invite);
        picker.startGame();
        assert picker.finished && picker.invites == 1;
        assert picker.started.extras.equals(java.util.Map.of("RECOMPLAUNCHER", "1"));
        HaloActivity game = new HaloActivity();
        game.setIntent(picker.started);
        game.startUpdates(false);
        assert game.managed && !game.updater.started;
        HaloActivity recreated = new HaloActivity();
        recreated.setIntent(ordinary);
        recreated.startUpdates(game.managed);
        assert !recreated.updater.started;
        LauncherActivity fresh = new LauncherActivity();
        fresh.setIntent(launch);
        fresh.onNewIntent(ordinary);
        fresh.startGame();
        assert fresh.started.extras.isEmpty();
        HaloActivity active = new HaloActivity();
        active.setIntent(fresh.started);
        fresh.started = null;
        fresh.startGame();
        assert fresh.started == null;
        active.startUpdates(false);
        assert active.updater.started;
        Dialog prompt = new Dialog();
        active.updater.dialog = prompt;
        active.onNewIntent(launch);
        active.onNewIntent(ordinary);
        active.updater.install(active);
        assert prompt.dismissed && active.updater.stopped && active.managed && active.started == null;
        HaloActivity next = new HaloActivity();
        ordinary.putExtra("RECOMPLAUNCHER", "true");
        next.setIntent(ordinary);
        next.startUpdates(false);
        next.updater.install(next);
        assert next.updater.started && next.started != null;
    }
}
"""
    with tempfile.TemporaryDirectory() as out:
        source = Path(out) / "LaunchTest.java"
        source.write_text(code, encoding="utf-8")
        subprocess.run(["javac", "--release", "17", "-d", out, source], check=True)
        subprocess.run(["java", "-ea", "-cp", out, "LaunchTest"], check=True, timeout=30)


def check_apk(folder):
    with ZipFile(folder / "OpenCE.apk") as app:
        for notice in folder.glob("*.txt"):
            if app.read("assets/" + notice.name) != notice.read_bytes():
                raise ValueError(f"{notice.name} differs from the archive")
        if not app.read("assets/LICENSE.txt") or "lib/arm64-v8a/libopence.so" not in app.namelist():
            raise ValueError("Missing licence or ARM64 library")


if __name__ == "__main__":
    test_launch()
    for variant in ("debug", "release"):
        check_apk(ROOT / "dist" / ("halo-android-" + variant))
