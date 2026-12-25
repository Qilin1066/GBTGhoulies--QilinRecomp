package io.github.qilin1066.ghoulies;

import android.Manifest;
import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.NotificationManager;
import android.content.ActivityNotFoundException;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ShortcutInfo;
import android.content.pm.ShortcutManager;
import android.content.res.Configuration;
import android.graphics.Insets;
import android.graphics.drawable.Icon;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.os.storage.StorageManager;
import android.os.storage.StorageVolume;
import android.provider.DocumentsContract;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.accessibility.AccessibilityManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import org.libsdl.app.TouchPad;

// The app's first screen: takes the player's own Xbox disc, builds the game from it on the device
// and starts it. The work itself is Job's, which goes on without this screen.
public final class LauncherActivity extends Activity {
    private static final int IMPORT_FOLDER = 1, EXPORT_LOG = 2, IMPORT_IMAGE = 3, BACK_UP = 4, RESTORE = 5, OPENED = 6;
    private static final String PLAY = "io.github.qilin1066.PLAY";
    private static final String STAGING = "disc.importing";
    private static final String RELEASES = "https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/releases";
    private static boolean tidied;
    private static LauncherActivity front;
    // {title, text} of what went wrong, the first being shown: kept when the screen is made again.
    private static final ArrayDeque<String[]> PROBLEMS = new ArrayDeque<>();

    private final Runnable watcher = this::update;
    private TextView status, detail;
    private ProgressBar bar;
    private Button play, image, folder, place, touch, arrange, backUp, restore, space, log;
    private View column;
    private AlertDialog problem;
    // The question about a file the player has chosen, asked again when the screen is made again.
    private AlertDialog question;
    private int asking;
    private Uri askedOf;
    // A card put in or taken out.
    private final StorageManager.StorageVolumeCallback volumes = new StorageManager.StorageVolumeCallback() {
        @Override public void onStateChanged(StorageVolume volume) { update(); }
    };

    static boolean inFront() { return front != null; }

    // Straight to the game: the icon's shortcut, and the finished build's notification. (Not with
    // CLEAR_TOP, here or below: it would end a game that waits in the background.)
    static Intent playIntent(Context context) {
        return new Intent(PLAY).setClass(context, LauncherActivity.class)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
    }

    // What the app's icon does: back to where the player was.
    static Intent openIntent(Context context) {
        return new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER).setClass(context, LauncherActivity.class)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    }

    // The icon, where the app was begun another way (the Play shortcut): Android puts a new screen
    // over what is there, a waiting game too, instead of going back to it.
    private boolean overOwnScreen() {
        if (!Intent.ACTION_MAIN.equals(getIntent().getAction()) || isTaskRoot()) return false;
        for (ActivityManager.AppTask task : getSystemService(ActivityManager.class).getAppTasks())  // (those this app began)
            if (task.getTaskInfo().taskId == getTaskId()) return true;
        return false;
    }

    static File gameFolder(Context context) {
        return DeviceBuild.importedImage(context, importDestination(context));
    }

    private static File importDestination(Context context) {
        File directory = context.getExternalFilesDir(null);
        return new File(directory != null ? directory : context.getFilesDir(), "disc");
    }

    // Where the player wants the disc kept, if not in the usual place: another storage's folder of
    // the app's. Null too while that storage isn't there.
    private File chosenPlace() {
        String chosen = choices().getString("place", "");
        for (File folder : places()) if (folder.getPath().equals(chosen)) return folder;
        return null;
    }

    // The app's folder on each storage there is, the usual one first.
    private List<File> places() {
        List<File> places = new ArrayList<>();
        for (File folder : getExternalFilesDirs(null))
            if (folder != null && Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(folder))) places.add(folder);
        return places;
    }

    private String placeName(File folder) {
        StorageVolume volume = getSystemService(StorageManager.class).getStorageVolume(folder);
        return volume == null ? folder.getPath() : volume.getDescription(this);
    }

    static File gameLog(Context context) {
        return new File(Saves.dataFolder(context), context.getString(R.string.qilin_game) + ".log");
    }

    private SharedPreferences choices() { return getSharedPreferences("launcher", MODE_PRIVATE); }

    // ---- The screen

    private TextView text(ViewGroup into, int size, boolean bold) {
        TextView view = new TextView(this);
        view.setTextSize(size);
        if (bold) view.setTypeface(null, android.graphics.Typeface.BOLD);
        view.setPadding(0, dp(4), 0, dp(4));
        into.addView(view);
        return view;
    }

    private void heading(ViewGroup into, int words) {
        TextView view = text(into, 16, true);
        view.setText(words);
        view.setPadding(0, dp(20), 0, dp(4));
        view.setAccessibilityHeading(true);
    }

    private Button button(ViewGroup into, int words, Runnable action) {
        Button view = new Button(this);
        view.setAllCaps(false);
        view.setText(words);
        view.setMinHeight(dp(48));
        view.setForeground(getDrawable(R.drawable.focus));  // which one a remote is on, seen from across a room
        view.setOnClickListener(v -> action.run());
        into.addView(view);
        return view;
    }

    private int columnWidth(Configuration screen) {
        return screen.screenWidthDp > 560 ? dp(560) : ViewGroup.LayoutParams.MATCH_PARENT;
    }

    @Override public void onConfigurationChanged(Configuration screen) {  // turned or unfolded
        super.onConfigurationChanged(screen);
        column.getLayoutParams().width = columnWidth(screen);
        column.requestLayout();
    }

    private int dp(int size) { return Math.round(size * getResources().getDisplayMetrics().density); }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        if (state == null && overOwnScreen()) {
            finish();
            return;
        }
        Uri again = state == null ? null : state.getParcelable("asked-of", Uri.class);
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        TextView name = text(view, 28, true);
        name.setText(R.string.app_name);
        name.setAccessibilityHeading(true);
        text(view, 14, false).setText(getString(R.string.about, BuildConfig.VERSION_NAME));
        status = text(view, 18, true);
        // Said by TalkBack as it changes; the percentage, which changes all the time, isn't.
        status.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        detail = text(view, 14, false);
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(100);
        view.addView(bar);
        play = button(view, R.string.play, this::playOrBuild);
        image = button(view, R.string.choose_image, () -> choose(new Intent(Intent.ACTION_OPEN_DOCUMENT)
            .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), IMPORT_IMAGE));
        folder = button(view, R.string.choose_folder, () -> choose(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), IMPORT_FOLDER));
        place = button(view, R.string.place, this::choosePlace);
        touch = button(view, R.string.touch, this::chooseTouch);
        arrange = button(view, R.string.arrange, () -> startActivity(new Intent(this, TouchLayoutActivity.class)));
        if (!hasTouch()) {
            touch.setVisibility(View.GONE);
            arrange.setVisibility(View.GONE);
        }
        heading(view, R.string.saves);
        backUp = button(view, R.string.back_up, () -> {
            if (closedForSaves()) choose(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip")
                .addCategory(Intent.CATEGORY_OPENABLE)
                .putExtra(Intent.EXTRA_TITLE, getString(R.string.qilin_game) + "-saves.zip"), BACK_UP);
        });
        restore = button(view, R.string.restore, () -> {
            if (closedForSaves()) choose(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                .setType("*/*"), RESTORE);
        });
        heading(view, R.string.more);
        button(view, R.string.help, () -> message(getString(R.string.help), getString(R.string.help_text)));
        log = button(view, R.string.save_log, () -> choose(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
            .addCategory(Intent.CATEGORY_OPENABLE)
            .putExtra(Intent.EXTRA_TITLE, getString(R.string.qilin_game) + "-log.txt"), EXPORT_LOG));
        space = button(view, R.string.free_space, this::freeSpace);
        button(view, R.string.new_version, () -> open(new Intent(Intent.ACTION_VIEW, Uri.parse(RELEASES))));

        // On a tablet or an unfolded phone, a column in the middle rather than buttons a hand wide.
        FrameLayout middle = new FrameLayout(this);
        middle.addView(view, new FrameLayout.LayoutParams(columnWidth(getResources().getConfiguration()),
            ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL));
        column = view;
        ScrollView scroll = new ScrollView(this);
        scroll.addView(middle);
        // Android 15 draws the app under the status and navigation bars.
        boolean television = (getResources().getConfiguration().uiMode & Configuration.UI_MODE_TYPE_MASK) == Configuration.UI_MODE_TYPE_TELEVISION;
        int side = television ? dp(48) : dp(20), end = television ? dp(28) : dp(20);  // (a television may cut its edges off)
        view.setPadding(side, end, side, end);
        scroll.setClipToPadding(false);
        scroll.setOnApplyWindowInsetsListener((v, insets) -> {
            Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return WindowInsets.CONSUMED;
        });
        setContentView(scroll);
        if (!tidied && Job.current() == null) {
            tidied = true;
            Context app = getApplicationContext();
            new Thread(() -> DeviceBuild.tidy(app, importDestination(app), STAGING), "tidy").start();
            PlayedImage.dropOthers(app, again);
            // (A build cut short says so itself: UNFINISHED.)
            if (Job.COPY.equals(Job.takeCutShort(app))) PROBLEMS.add(new String[] { getString(R.string.copy_failed), getString(R.string.copy_cut_short) });
        }
        // There for the Files app before the game's first start: texture packs can be put in first.
        if (Saves.dataFolder(this).mkdirs())
            getContentResolver().notifyChange(DocumentsContract.buildRootsUri(getPackageName() + ".files"), null);
        update();
        (play.isEnabled() ? play : image).requestFocus();  // for a controller or a remote: its A button does the next thing
        if (again != null && Job.current() == null) ask(state.getInt("asking"), again);
        // Not from the recent apps' list, which starts the app with the intent of days ago.
        if (state == null && (getIntent().getFlags() & Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY) == 0) asked(getIntent());
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }

    @Override protected void onStart() {
        super.onStart();
        front = this;
        JobService.clearEndNote(this);
        Job.watch(watcher);
        update();
        getSystemService(StorageManager.class).registerStorageVolumeCallback(getMainExecutor(), volumes);
        showProblem();
        String ended = Job.current() == null ? Report.unexpectedEnd(this, choices()) : null;
        if (ended != null) problem(getString(R.string.game_ended), ended);
    }

    @Override protected void onStop() {
        if (front == this) front = null;
        Job.unwatch(watcher);
        getSystemService(StorageManager.class).unregisterStorageVolumeCallback(volumes);
        super.onStop();
    }

    @Override protected void onDestroy() {
        if (problem != null) {  // said again by the screen that comes after this one
            problem.setOnDismissListener(null);
            problem.dismiss();
        }
        if (question != null) {
            question.setOnDismissListener(null);
            question.dismiss();
        }
        super.onDestroy();
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        if (question == null) return;
        state.putInt("asking", asking);
        state.putParcelable("asked-of", askedOf);
    }

    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        asked(intent);
    }

    // What the app was opened for, beside its own screen.
    private void asked(Intent intent) {
        if (PLAY.equals(intent.getAction())) {
            if (Job.current() == null && play.isEnabled() && DeviceBuild.ready(this)) playOrBuild();
        } else sharedImage(intent);
    }

    private Boolean shortcutSet;  // null: as the app's last start left it

    // "Play" on a long press of the app's icon, while there is something to play.
    private void playShortcut(boolean ready) {
        if (shortcutSet != null && ready == shortcutSet) return;
        shortcutSet = ready;
        ShortcutManager shortcuts = getSystemService(ShortcutManager.class);
        if (shortcuts == null) return;  // (a television's)
        try {
            if (ready) shortcuts.setDynamicShortcuts(List.of(new ShortcutInfo.Builder(this, "play")
                .setShortLabel(getString(R.string.play)).setIcon(Icon.createWithResource(this, R.mipmap.ic_launcher))
                .setIntent(playIntent(this)).build()));
            else shortcuts.removeAllDynamicShortcuts();
        } catch (IllegalStateException | IllegalArgumentException e) {
            android.util.Log.w("QilinLauncher", "Cannot set the Play shortcut", e);
        }
    }

    // A disc image opened with the app, or shared to it, from another one.
    private void sharedImage(Intent intent) {
        Uri uri = Intent.ACTION_VIEW.equals(intent.getAction()) ? intent.getData()
            : Intent.ACTION_SEND.equals(intent.getAction()) ? intent.getParcelableExtra(Intent.EXTRA_STREAM, Uri.class) : null;
        if (uri == null || !"content".equals(uri.getScheme())) return;
        if (Job.current() != null) {
            message(getString(R.string.app_name), getString(R.string.busy));
            return;
        }
        ask(OPENED, uri);
    }

    // What to do with a file: one opened with the app, a disc image or a backup.
    private void ask(int about, Uri uri) {
        Context app = getApplicationContext();
        AlertDialog.Builder box = new AlertDialog.Builder(this).setNegativeButton(android.R.string.cancel, null);
        switch (about) {
        case OPENED:
            box.setTitle(R.string.app_name).setMessage(R.string.use_disc)
                .setPositiveButton(R.string.use, (dialog, which) -> chosen(IMPORT_IMAGE, uri));
            break;
        case IMPORT_IMAGE:
            box.setTitle(R.string.image_how).setMessage(R.string.image_how_more)
                .setPositiveButton(R.string.image_play, (dialog, which) ->
                    importDisc((target, progress) -> readImage(app, () -> PlayedImage.link(app, uri, target, progress))))
                .setNeutralButton(R.string.image_copy, (dialog, which) -> copyImage(app, uri));
            break;
        case RESTORE:
            box.setTitle(R.string.restore).setMessage(R.string.restore_sure)
                .setPositiveButton(R.string.restore, (dialog, which) -> work(R.string.restoring, R.string.restored, R.string.restore, progress -> {
                    try (Outside outside = new Outside(); InputStream input = outside.input(() -> input(app, uri))) {
                        Saves.restore(app, input);
                    }
                }));
            break;
        default:
            return;
        }
        asking = about;
        askedOf = uri;
        // (An answer may ask the next question before this one is gone.)
        question = box.setOnDismissListener(dialog -> { if (dialog == question) question = null; }).show();
    }

    private boolean hasTouch() { return getPackageManager().hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN); }

    private void update() {
        Job job = Job.current();
        boolean working = job != null;
        // Without the notification's service (Android refused it) a dark screen would let the
        // device put the work to sleep.
        if (working && !JobService.running()) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        for (Button button : new Button[] { image, folder, place, touch, arrange, log, space }) button.setEnabled(!working);
        bar.setVisibility(working ? View.VISIBLE : View.GONE);
        if (working) {
            backUp.setEnabled(false);
            restore.setEnabled(false);
            int percent = Job.percent();
            bar.setIndeterminate(percent < 0);
            if (percent >= 0) bar.setProgress(percent);
            say(status, job.title);
            boolean told = getSystemService(NotificationManager.class).areNotificationsEnabled();
            say(detail, Job.stopping() ? getString(R.string.stopping) : told ? Job.text() : Job.text() + "\n\n" + getString(R.string.notes_off));
            play.setText(R.string.stop);
            play.setEnabled(!Job.stopping());
            return;
        }
        String vulkan = Report.vulkan(this);
        boolean supported = supported(this);
        DeviceBuild.State state = DeviceBuild.state(this);
        int said = R.string.ready, more = R.string.ready_more;
        switch (state) {
        case NO_DISC: said = R.string.no_disc; more = R.string.no_disc_more; break;
        case CARD_OUT: said = R.string.card_out; more = R.string.card_out_more; break;
        case IMAGE_GONE: said = R.string.image_gone; more = R.string.image_gone_more; break;
        case NOT_BUILT: said = R.string.not_built; more = R.string.not_built_more; break;
        case UNFINISHED: said = R.string.unfinished; more = R.string.unfinished_more; break;
        case UPDATED: said = R.string.updated; more = R.string.updated_more; break;
        default: break;
        }
        String about = getString(more);
        if (state == DeviceBuild.State.NO_DISC) {
            // Said before anything is chosen. A disc's copy is 3 GB at the most.
            long building = DeviceBuild.roomToBuild(this), copying = building + (3L << 30);
            File to = chosenPlace();
            long free = DeviceBuild.freeBytes(this, to != null ? to : getFilesDir());
            boolean tight = free < copying;
            if (to != null && DeviceBuild.onCard(this, to)) {  // (the copy there, the build on the device)
                long own = DeviceBuild.freeBytes(this, getFilesDir());
                tight = own < building || free < copying - building;
                if (own < building) free = own;
            }
            if (tight) about += "\n\n" + getString(R.string.room_short, free >> 20, copying >> 20, building >> 20);
        }
        playShortcut(supported && state == DeviceBuild.State.READY);
        say(status, supported ? getString(said) : getString(R.string.no_vulkan));
        say(detail, supported ? about : vulkan.isEmpty() ? getString(R.string.no_vulkan_none)
                                                                   : getString(R.string.no_vulkan_more, vulkan));
        play.setText(state == DeviceBuild.State.READY || state == DeviceBuild.State.IMAGE_GONE ? R.string.play
            : state == DeviceBuild.State.UNFINISHED ? R.string.build_on : R.string.build);
        play.setEnabled(supported && state != DeviceBuild.State.NO_DISC && state != DeviceBuild.State.CARD_OUT
            && state != DeviceBuild.State.IMAGE_GONE);
        image.setText(state == DeviceBuild.State.NO_DISC ? R.string.choose_image : R.string.change_image);
        folder.setText(state == DeviceBuild.State.NO_DISC ? R.string.choose_folder : R.string.change_folder);
        touch.setText(getString(R.string.touch_now, getResources().getStringArray(R.array.touch_choices)[touchChoice()]));
        List<File> places = places();
        File kept = chosenPlace();
        place.setVisibility(places.size() > 1 ? View.VISIBLE : View.GONE);
        if (places.size() > 1) place.setText(getString(R.string.place, placeName(kept != null ? kept : places.get(0))));
        backUp.setEnabled(Saves.any(this));
        restore.setEnabled(true);
        if (inFront()) {
            String[] failure = Job.takeFailure(this);
            if (failure != null) problem(failure[0], failure[1]);
            String finished = Job.takeFinished();
            if (finished != null) Toast.makeText(this, finished, Toast.LENGTH_LONG).show();
        }
    }

    private static boolean supported(Context context) {
        return context.getPackageManager().hasSystemFeature(PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x00403000);
    }

    // Set only when it changes: TalkBack would say it again.
    private static void say(TextView view, String text) {
        if (!text.contentEquals(view.getText())) view.setText(text);
    }

    private void message(String title, String text) {
        AlertDialog dialog = new AlertDialog.Builder(this).setTitle(title).setMessage(text)
            .setPositiveButton(android.R.string.ok, null).show();
        selectable(dialog);
    }

    // What went wrong, with the log to report it a tap away.
    private void problem(String title, String text) {
        PROBLEMS.add(new String[] { title, text });
        showProblem();
    }

    private void showProblem() {
        if (problem != null || PROBLEMS.isEmpty() || isFinishing()) return;
        String[] said = PROBLEMS.peek();
        problem = new AlertDialog.Builder(this).setTitle(said[0]).setMessage(said[1])
            .setPositiveButton(android.R.string.ok, null)
            .setNeutralButton(R.string.save_log, (d, which) -> log.performClick())
            .setOnDismissListener(d -> {
                problem = null;
                PROBLEMS.poll();
                showProblem();
            }).show();
        selectable(problem);
    }

    private static void selectable(AlertDialog dialog) {
        TextView text = dialog.findViewById(android.R.id.message);
        if (text != null) text.setTextIsSelectable(true);
    }

    // ---- What the buttons do

    private boolean open(Intent intent) {
        try {
            startActivity(intent);
            return true;
        } catch (ActivityNotFoundException e) {
            message(getString(R.string.app_name), getString(R.string.no_browser, RELEASES));
            return false;
        }
    }

    private void choose(Intent picker, int request) {
        // Some TVs and handhelds come without Android's Files app, or with a stand-in for it that
        // only says so: the app's own folder does there, which a computer or a file manager reaches.
        ComponentName there = picker.resolveActivity(getPackageManager());
        if (there != null && there.getPackageName().contains("frameworkpackagestubs")) {
            chooseHere(picker, request);
            return;
        }
        try {
            startActivityForResult(picker, request);
        } catch (ActivityNotFoundException e) {
            chooseHere(picker, request);
        }
    }

    private void chooseHere(Intent picker, int request) {
        List<File> places = places();
        if (places.isEmpty()) return;
        String name = picker.getStringExtra(Intent.EXTRA_TITLE);
        if (name != null) {  // something to write
            File file = new File(places.get(0), name);
            chosen(request, Uri.fromFile(file));
            Toast.makeText(this, getString(R.string.saved_at, file.getPath()), Toast.LENGTH_LONG).show();
            return;
        }
        List<File> found = new ArrayList<>();
        StringBuilder folders = new StringBuilder();
        for (File place : places) {
            folders.append('\n').append(place.getPath());
            File[] files = place.listFiles();
            if (files != null) for (File file : files) {
                String lower = file.getName().toLowerCase(Locale.ROOT);
                if (request == IMPORT_IMAGE ? lower.endsWith(".iso") || lower.endsWith(".xiso")
                    : request == RESTORE ? lower.endsWith(".zip")
                    : !lower.equals("disc") && new File(file, DocumentTree.BOOT).isFile()) found.add(file);
            }
        }
        if (found.isEmpty()) {
            message(getString(R.string.app_name), getString(R.string.no_picker, folders.toString()));
            return;
        }
        String[] names = new String[found.size()];
        for (int i = 0; i < names.length; ++i) names[i] = found.get(i).getName();
        new AlertDialog.Builder(this).setTitle(R.string.app_name)
            .setItems(names, (dialog, which) -> chosen(request, Uri.fromFile(found.get(which))))
            .setNegativeButton(android.R.string.cancel, null).show();
    }

    private void choosePlace() {
        List<File> places = places();
        String[] names = new String[places.size()];
        for (int i = 0; i < names.length; ++i)
            names[i] = getString(R.string.place_free, placeName(places.get(i)), DeviceBuild.freeBytes(this, places.get(i)) >> 20);
        new AlertDialog.Builder(this).setTitle(R.string.place_title)
            .setItems(names, (dialog, which) -> keepAt(places.get(which), places.get(which).equals(getExternalFilesDir(null))))
            .setNegativeButton(android.R.string.cancel, null).show();
    }

    // The next copy goes there; the one there is, if it is elsewhere, is moved when the player agrees.
    private void keepAt(File folder, boolean usual) {
        File now = gameFolder(this);
        SharedPreferences choices = choices();
        Runnable choice = () -> choices.edit().putString("place", usual ? "" : folder.getPath()).apply();
        if (!DeviceRecipe.identityFile(this).isFile() || now.toPath().startsWith(folder.toPath())) {
            choice.run();
            update();
            return;
        }
        if (Saves.gameRuns(this)) {
            message(getString(R.string.app_name), getString(R.string.close_game));
            return;
        }
        Context app = getApplicationContext();
        new AlertDialog.Builder(this).setTitle(R.string.place_title).setMessage(R.string.move_sure)
            .setPositiveButton(R.string.move, (dialog, which) -> {
                work(R.string.moving, R.string.moved, R.string.move_failed, progress -> {
                    DeviceBuild.importImage(app, importDestination(app), usual ? null : folder, true, STAGING,
                        target -> DiscImport.copy(app, new FileTree(now), target, false, progress));
                    choice.run();  // (stopped or failed, the disc is still where it was, and the screen says so)
                });
            }).setNegativeButton(android.R.string.cancel, null).show();
    }

    private int touchChoice() { return Math.max(0, Math.min(2, choices().getInt(GameActivity.TOUCH, TouchControls.AUTOMATIC))); }

    private void chooseTouch() {
        new AlertDialog.Builder(this).setTitle(R.string.touch)
            .setSingleChoiceItems(R.array.touch_choices, touchChoice(), (dialog, which) -> {
                choices().edit().putInt(GameActivity.TOUCH, which).apply();
                dialog.dismiss();
                update();
            }).setNegativeButton(android.R.string.cancel, null).show();
    }

    private void playOrBuild() {
        if (Job.current() != null) {
            if (!Job.justBegun()) Job.stop(null);
            return;
        }
        if (DeviceBuild.ready(this)) {
            if (Saves.gameRuns(this)) {
                backToGame(80);
                return;
            }
            try {
                Saves.recover(this);  // before the game makes new saves in their place
            } catch (IOException e) {
                problem(getString(R.string.restore), e.getMessage() != null ? e.getMessage() : e.toString());
                return;
            }
            // Said before the game is there, where nothing could be pressed to leave it.
            boolean reading = getSystemService(AccessibilityManager.class).isTouchExplorationEnabled();
            if ((!hasTouch() || reading) && !TouchPad.realOne(this)) {
                new AlertDialog.Builder(this).setTitle(R.string.play)
                    .setMessage(hasTouch() ? R.string.talkback_controls : R.string.no_controller)
                    .setPositiveButton(R.string.play_anyway, (dialog, which) -> startGame())
                    .setNegativeButton(android.R.string.cancel, null).show();
            } else startGame();
            return;
        }
        int charge = lowCharge(this);
        if (charge > 0) {
            new AlertDialog.Builder(this).setTitle(R.string.build).setMessage(getString(R.string.battery_low, charge))
                .setPositiveButton(R.string.build_anyway, (dialog, which) -> build())
                .setNegativeButton(android.R.string.cancel, null).show();
        } else build();
    }

    // The game that waits in the background comes to the front again. One that has just been left still
    // has its process for a moment, in which SDL starts no other
    // (six seconds when its save is slow): that is waited for, eight seconds at most.
    private void backToGame(int tries) {
        if (tries == 0 || Report.playing(this).isFile()) startGame();
        else if (!Saves.gameRuns(this)) playOrBuild();
        else play.postDelayed(() -> {
            if (inFront() && !isFinishing()) backToGame(tries - 1);
        }, 100);
    }

    private void startGame() {
        startActivity(new Intent(this, GameActivity.class).putExtra(GameActivity.TOUCH, touchChoice()));
    }

    // The battery's percentage where it may not last for a build, else 0.
    private static int lowCharge(Context context) {
        BatteryManager battery = context.getSystemService(BatteryManager.class);
        int charge = battery.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY);
        return charge > 0 && charge < 25 && !battery.isCharging() ? charge : 0;
    }

    private void build() {
        choices().edit().remove("gone-on").apply();
        if (build(this)) askForNotes();
    }

    // Without a screen too: JobService takes up a build Android had ended the app in.
    static boolean build(Context context) {
        Context app = context.getApplicationContext();
        return Job.start(app, app.getString(R.string.building), app.getString(R.string.build_done), app.getString(R.string.build_failed),
            progress -> {
                Job.doing(app, Job.BUILD);
                DeviceBuild.build(app, progress);
            });
    }

    // `done` 0: nothing to tell once it has ended.
    private void work(int title, int done, int failed, Job.Task task) {
        if (Job.start(this, getString(title), done == 0 ? null : getString(done), getString(failed), task)) askForNotes();
    }

    private void askForNotes() {
        // Asked for when there is something to show; the work doesn't wait for the answer.
        if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED &&
            !choices().getBoolean("notes-asked", false)) {
            choices().edit().putBoolean("notes-asked", true).apply();
            requestPermissions(new String[] { Manifest.permission.POST_NOTIFICATIONS }, 1);
        }
    }

    private boolean closedForSaves() {
        if (!Saves.gameRuns(this)) return true;
        message(getString(R.string.saves), getString(R.string.close_game));
        return false;
    }

    private void freeSpace() {
        Context app = getApplicationContext();
        space.setEnabled(false);
        new Thread(() -> {
            long spare = 0, disc = 0;
            try {
                spare = DeviceBuild.spareBytes(app);
                disc = DeviceBuild.treeBytes(gameFolder(app).toPath());
            } catch (IOException ignored) {}  // what was counted so far
            long spareMb = DiscImport.megabytes(spare), discMb = DiscImport.megabytes(disc);
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                update();
                new AlertDialog.Builder(this).setTitle(R.string.free_space)
                    .setItems(new String[] { getString(R.string.space_compiler, spareMb), getString(R.string.space_disc, discMb) },
                        (dialog, which) -> sureToFree(which == 1))
                    .setNegativeButton(android.R.string.cancel, null).show();
            });
        }, "space").start();
    }

    private void sureToFree(boolean disc) {
        Context app = getApplicationContext();
        if (disc && Saves.gameRuns(this)) {
            message(getString(R.string.free_space), getString(R.string.close_game));
            return;
        }
        DeviceBuild.State state = DeviceBuild.state(this);
        boolean built = state == DeviceBuild.State.READY || state == DeviceBuild.State.IMAGE_GONE || state == DeviceBuild.State.CARD_OUT;
        new AlertDialog.Builder(this).setTitle(R.string.free_space)
            .setMessage(disc ? R.string.space_disc_sure : built ? R.string.space_compiler_sure : R.string.space_unbuilt_sure)
            .setPositiveButton(R.string.delete, (dialog, which) -> work(R.string.deleting, 0, R.string.free_space, progress -> {
                if (disc) DeviceBuild.removeDisc(app, importDestination(app));
                else DeviceBuild.freeSpare(app);
            })).setNegativeButton(android.R.string.cancel, null).show();
    }

    private void selfTest() {
        Context app = getApplicationContext();
        work(R.string.building, 0, R.string.build_failed, progress -> {
            String result;
            try {
                DeviceBuild.selfTest(app, progress);
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            java.nio.file.Files.write(DeviceBuild.log(app).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
        });
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        chosen(request, data.getData());
    }

    // A file or a folder to work with: the picker's, another app's or one of the app's own folder.
    private void chosen(int request, Uri uri) {
        if (Job.current() != null) return;
        boolean own = "file".equals(uri.getScheme());
        Context app = getApplicationContext();
        switch (request) {
        case IMPORT_FOLDER:
            // Kept for as long as the copy runs: the picker's own permission ends with this screen.
            boolean kept = !own && keepAccess(app, uri);
            if (!importDisc((target, progress) -> {
                try (Outside outside = new Outside()) {
                    DiscSource disc = outside.source(() -> own ? new FileTree(new File(uri.getPath())) : new DocumentTree(app, uri));
                    DiscImport.copy(app, disc, target, true, progress);
                } finally {
                    if (kept) dropAccess(app, uri);
                }
            }) && kept) dropAccess(app, uri);
            break;
        case IMPORT_IMAGE:
            // Played from where it is, if it is a file of this device's that may be read again later.
            if (PlayedImage.local(uri) && (own || keepAccess(app, uri))) ask(IMPORT_IMAGE, uri);
            else copyImage(app, uri);
            break;
        case EXPORT_LOG:
            work(R.string.saving, 0, R.string.save_log, progress -> {
                try (Outside outside = new Outside(); OutputStream output = outside.output(() -> output(app, uri))) {
                    Report.write(app, output);
                }
            });
            break;
        case BACK_UP:
            work(R.string.saving, R.string.saved, R.string.back_up, progress -> {
                if (!own) {
                    File before = File.createTempFile("before", ".zip", app.getCacheDir()), ready = File.createTempFile("backup", ".zip", app.getCacheDir());
                    try (Outside outside = new Outside()) {
                        outside.replace(before, ready, () -> backUp(app, ready), () -> input(app, uri), () -> output(app, uri),
                            () -> DocumentsContract.deleteDocument(app.getContentResolver(), uri));
                    }
                    return;
                }
                // (In the app's own folder it has the name of the backup before it, which stays until this one is whole.)
                File whole = new File(uri.getPath()), part = new File(uri.getPath() + ".part");
                try {
                    backUp(app, part);
                    if (!part.renameTo(whole)) throw new IOException(app.getString(R.string.cannot_write));
                } catch (IOException | RuntimeException e) {
                    part.delete();
                    throw e;
                }
            });
            break;
        case RESTORE:
            ask(RESTORE, uri);
            break;
        default:
            break;
        }
    }

    private static void backUp(Context app, File to) throws IOException {
        try (OutputStream output = new FileOutputStream(to)) {
            Saves.backUp(app, output);
        }
    }

    // A copy of an image reads it to the end with this screen gone, by the descriptor it holds.
    private void copyImage(Context app, Uri uri) {
        importDisc((target, progress) -> readImage(app, () -> {
            try (Outside outside = new Outside()) {
                DiscSource disc = outside.source(() -> {
                    ParcelFileDescriptor file = outside.keep(PlayedImage.openAny(app, uri));
                    if (file.getStatSize() < 0) throw new IOException(app.getString(R.string.image_not_here));  // a stream, from a cloud
                    return PlayedImage.disc(outside, file);
                });
                DiscImport.copy(app, disc, target, true, progress);
            }
        }));
    }

    private static void readImage(Context app, DeviceBuild.LockedOperation work) throws IOException, InterruptedException {
        try {
            work.run();
        } catch (XboxDisc.BadImage e) {
            throw new IOException(e.notADisc ? app.getString(R.string.not_an_image)
                                             : app.getString(R.string.image_damaged, e.getMessage()), e);
        }
    }

    private interface DiscCopy {
        void copy(File target, Job.Progress progress) throws IOException, InterruptedException;
    }

    private static boolean keepAccess(Context app, Uri uri) {
        try {
            app.getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            return true;
        } catch (SecurityException e) {
            return false;  // (a file manager that doesn't offer it: the copy works while this screen is there)
        }
    }

    private static void dropAccess(Context app, Uri uri) {
        try {
            app.getContentResolver().releasePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException e) {
            // Gone already.
        }
    }

    // False when nothing was begun.
    private boolean importDisc(DiscCopy copy) {
        if (Saves.gameRuns(this)) {  // it reads the disc's files as it plays
            message(getString(R.string.app_name), getString(R.string.close_game));
            return false;
        }
        Context app = getApplicationContext();
        File place = chosenPlace();
        work(R.string.copying, R.string.copied, R.string.copy_failed, progress -> {
            Job.doing(app, Job.COPY);
            DeviceBuild.importImage(app, importDestination(app), place, false, STAGING, target -> copy.copy(target, progress));
            Job.doing(app, null);
            PlayedImage.dropOthers(app, null);
            // Straight on: the player may have left it to itself.
            if (!supported(app) || lowCharge(app) > 0) return;
            progress.stage(app.getString(R.string.building), app.getString(R.string.build_done), app.getString(R.string.build_failed));
            app.getSharedPreferences("launcher", MODE_PRIVATE).edit().remove("gone-on").apply();
            Job.doing(app, Job.BUILD);
            DeviceBuild.build(app, progress);
        });
        return true;
    }

    // "wt": a shorter file written over a longer one leaves none of the old one's end.
    private static OutputStream output(Context app, Uri uri) throws IOException {
        Exception why = null;
        try {
            OutputStream output = app.getContentResolver().openOutputStream(uri, "wt");
            if (output != null) return output;
        } catch (IOException | RuntimeException e) {  // its drive gone, a provider that takes no files
            why = e;
        }
        throw new Trouble.Told(app.getString(R.string.cannot_write), why);
    }

    private static InputStream input(Context app, Uri uri) throws IOException {
        Exception why = null;
        try {
            InputStream input = app.getContentResolver().openInputStream(uri);
            if (input != null) return input;
        } catch (IOException | RuntimeException e) {
            why = e;
        }
        throw new Trouble.Told(app.getString(R.string.image_unreadable), why);
    }
}
