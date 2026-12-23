package io.github.qilin1066.ghoulies;

import android.content.Context;
import android.content.Intent;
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
    private TextToSpeech engine;
    private boolean ready, closed;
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
        if (closed) return;
        waiting.add(new Words(text, language, rate));
        if (engine == null) engine = new TextToSpeech(context, this::started);
        else if (ready) speakWaiting();
    }

    private synchronized void started(int status) {
        if (closed) return;
        ready = status == TextToSpeech.SUCCESS;
        if (ready) speakWaiting();
        else waiting.clear();  // (nothing to read with after all)
    }

    private void speakWaiting() {
        for (Words words; (words = waiting.poll()) != null;) {
            Locale wanted = locale(words.language);
            // Without a voice for it the player's own reads: better than silence.
            if (engine.isLanguageAvailable(wanted) >= TextToSpeech.LANG_AVAILABLE) engine.setLanguage(wanted);
            engine.setSpeechRate(words.rate / 100f);
            engine.speak(words.text, TextToSpeech.QUEUE_ADD, null, "qilin");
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
