package io.github.qilin1066.ghoulies;

import android.content.Context;
import android.content.Intent;
import android.os.SystemClock;
import android.provider.Settings;
import android.speech.tts.TextToSpeech;
import android.view.accessibility.AccessibilityManager;
import java.util.ArrayDeque;
import java.util.Locale;

// The device's own voice for the game's "Read aloud" (platform/speech.cpp, whose thread calls in
// here): Android's text-to-speech, started at the first words.
final class Voice {
    private static final class Words {
        final String text;
        final int language, rate;

        Words(String text, int language, int rate) {
            this.text = text;
            this.language = language;
            this.rate = rate;
        }
    }

    private final Context context;
    private static final long PAUSE = 10_000;  // milliseconds from one that failed to the next try

    private TextToSpeech engine;
    private boolean ready, closed;
    private int start;                    // which start of an engine: one given up says nothing any more
    private long notBefore = Long.MIN_VALUE;
    private final ArrayDeque<Words> waiting = new ArrayDeque<>();  // until the engine is there

    Voice(Context context) { this.context = context; }

    static boolean there(Context context) {
        return !context.getPackageManager().queryIntentServices(new Intent(TextToSpeech.Engine.INTENT_ACTION_TTS_SERVICE), 0).isEmpty();
    }

    static boolean screenReader(Context context) {
        AccessibilityManager manager = context.getSystemService(AccessibilityManager.class);
        return manager != null && manager.isEnabled() && manager.isTouchExplorationEnabled();
    }

    // XC_LANGUAGE's numbers.
    private static Locale locale(int language) {
        switch (language) {
        case 2: return Locale.JAPANESE;
        case 3: return Locale.GERMAN;
        case 4: return Locale.FRENCH;
        case 5: return new Locale("es");
        case 6: return Locale.ITALIAN;
        case 7: return Locale.KOREAN;
        case 8: return Locale.TRADITIONAL_CHINESE;
        default: return Locale.ENGLISH;
        }
    }

    // `rate` in percent of the player's own speed, which Android's settings have.
    synchronized void say(String text, int language, int rate) {
        if (closed || (engine == null && SystemClock.elapsedRealtime() < notBefore)) return;
        waiting.add(new Words(text, language, rate));
        if (engine == null) {
            int mine = ++start;
            TextToSpeech made = new TextToSpeech(context, status -> started(mine, status));
            if (mine == start) engine = made;
            else made.shutdown();  // (it said so before it was made: no engine to bind to)
        } else if (ready) {
            speakWaiting();
        }
    }

    // An engine that fails (it is being updated, or the phone has just started) is let go of, with the
    // words that waited, which are old by then: the first words after PAUSE start another.
    private synchronized void started(int which, int status) {
        if (closed || which != start) return;
        ready = status == TextToSpeech.SUCCESS;
        if (ready) {
            speakWaiting();
            return;
        }
        letGo();
    }

    private void letGo() {
        ++start;
        ready = false;
        waiting.clear();
        notBefore = SystemClock.elapsedRealtime() + PAUSE;
        if (engine != null) engine.shutdown();
        engine = null;
    }

    private void speakWaiting() {
        // What an app asks for takes the place of the speed set in Android's settings: it is counted in.
        int own = Settings.Secure.getInt(context.getContentResolver(), Settings.Secure.TTS_DEFAULT_RATE, 100);
        for (Words words; (words = waiting.poll()) != null;) {
            Locale wanted = locale(words.language);
            // Without a voice for it the player's own reads: better than silence.
            if (engine.isLanguageAvailable(wanted) >= TextToSpeech.LANG_AVAILABLE) engine.setLanguage(wanted);
            engine.setSpeechRate(words.rate / 100f * own / 100f);
            if (engine.speak(words.text, TextToSpeech.QUEUE_ADD, null, "qilin") == TextToSpeech.ERROR) {
                letGo();  // (updated or ended while the game runs: it would take no word any more)
                return;
            }
        }
    }

    synchronized void hush() {
        waiting.clear();
        if (ready) engine.stop();
    }

    synchronized void close() {
        closed = true;
        waiting.clear();
        if (engine != null) engine.shutdown();
        engine = null;
        ready = false;
    }
}
