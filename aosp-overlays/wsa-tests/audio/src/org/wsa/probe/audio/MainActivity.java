package org.wsa.probe.audio;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.media.AudioAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.MediaRecorder;
import android.media.ToneGenerator;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

public class MainActivity extends Activity {
    private static final String TAG = "WsaAudioProbe";
    private static final int REQ_RECORD_AUDIO = 1001;
    private static final int SAMPLE_RATE_48K = 48000;
    private static final int SAMPLE_RATE_16K = 16000;

    private AudioManager audioManager;
    private TextView statusView;
    private AudioMeterView meterView;
    private Button btnPlay440;
    private Button btnPlayStereo;
    private Button btnBeep;
    private Button btnStop;
    private Button btnRecordMic;

    private final AtomicBoolean playing = new AtomicBoolean(false);
    private final AtomicBoolean recording = new AtomicBoolean(false);
    private final AtomicLong totalFramesWritten = new AtomicLong(0);
    private volatile Thread playThread;
    private volatile String activeMode = "IDLE";
    private volatile double currentLevel = 0.0;
    private volatile int lastUnderruns = 0;
    private volatile String lastMicSummary = "not recorded yet";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        audioManager = (AudioManager) getSystemService(Context.AUDIO_SERVICE);

        float density = getResources().getDisplayMetrics().density;
        int pad = (int) (12 * density);
        int btnHeight = (int) (44 * density);
        int btnMargin = (int) (5 * density);

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(Color.rgb(246, 248, 252));

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.rgb(246, 248, 252));
        root.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("WSA Native Audio Probe (virtio-snd / WASAPI)");
        title.setTextSize(17f);
        title.setTextColor(Color.rgb(20, 32, 56));
        root.addView(
                title,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        meterView = new AudioMeterView(this);
        LinearLayout.LayoutParams meterLp =
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, (int) (60 * density));
        meterLp.topMargin = btnMargin;
        meterLp.bottomMargin = btnMargin;
        root.addView(meterView, meterLp);

        btnPlay440 = addActionButton(root, "1. Play 440 Hz Sine (Stereo)", btnHeight, btnMargin,
                v -> startTonePlayback(440.0, 440.0, "SINE_440"));
        btnPlayStereo = addActionButton(root, "2. Play Stereo L=440Hz / R=880Hz", btnHeight, btnMargin,
                v -> startTonePlayback(440.0, 880.0, "STEREO_440_880"));
        btnBeep = addActionButton(root, "3. Play System Tone + UI Click", btnHeight, btnMargin,
                v -> playSystemBeep());
        btnStop = addActionButton(root, "4. Stop Playback", btnHeight, btnMargin,
                v -> stopTonePlayback());
        btnRecordMic = addActionButton(root, "5. Record Mic 1.5s (48k+16k)", btnHeight, btnMargin,
                v -> triggerMicCapture());

        statusView = new TextView(this);
        statusView.setTextSize(12.5f);
        statusView.setTextColor(Color.rgb(30, 40, 55));
        statusView.setBackgroundColor(Color.WHITE);
        statusView.setPadding(pad / 2, pad / 2, pad / 2, pad / 2);
        LinearLayout.LayoutParams statusLp =
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        statusLp.topMargin = btnMargin;
        root.addView(statusView, statusLp);

        scroll.addView(
                root,
                new ViewGroup.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        setContentView(scroll);
        scroll.addOnLayoutChangeListener(
                (v, l, t, r, b, ol, ot, or, ob) -> {
                    if ((r - l) != (or - ol) || (b - t) != (ob - ot)) {
                        root.post(this::logButtonCoordinates);
                    }
                });
        root.post(this::logButtonCoordinates);
        refreshStatusText();
        handleIntentAction(getIntent());
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        handleIntentAction(intent);
    }

    @Override
    protected void onDestroy() {
        stopTonePlayback();
        super.onDestroy();
    }

    private Button addActionButton(
            LinearLayout parent,
            String label,
            int heightPx,
            int marginPx,
            View.OnClickListener listener) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setGravity(Gravity.CENTER);
        b.setText(label);
        b.setOnClickListener(listener);
        LinearLayout.LayoutParams lp =
                new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, heightPx);
        lp.topMargin = marginPx / 2;
        lp.bottomMargin = marginPx / 2;
        parent.addView(b, lp);
        return b;
    }

    private void logButtonCoordinates() {
        logViewCenter("btn_play_440", btnPlay440);
        logViewCenter("btn_play_stereo", btnPlayStereo);
        logViewCenter("btn_beep", btnBeep);
        logViewCenter("btn_stop", btnStop);
        logViewCenter("btn_record_mic", btnRecordMic);
    }

    private void logViewCenter(String name, View v) {
        if (v == null) {
            return;
        }
        int[] loc = new int[2];
        v.getLocationOnScreen(loc);
        int cx = loc[0] + v.getWidth() / 2;
        int cy = loc[1] + v.getHeight() / 2;
        Log.i(
                TAG,
                String.format(
                        Locale.US,
                        "G2_BTN name=%s cx=%d cy=%d w=%d h=%d",
                        name,
                        cx,
                        cy,
                        v.getWidth(),
                        v.getHeight()));
    }

    private void handleIntentAction(Intent intent) {
        if (intent == null) {
            return;
        }
        String action = intent.getStringExtra("audio_action");
        if (action == null || action.isEmpty()) {
            return;
        }
        if ("play_440".equalsIgnoreCase(action)) {
            ensureMediaVolumeUnmuted();
            startTonePlayback(440.0, 440.0, "SINE_440");
        } else if ("play_stereo".equalsIgnoreCase(action)) {
            ensureMediaVolumeUnmuted();
            startTonePlayback(440.0, 880.0, "STEREO_440_880");
        } else if ("beep".equalsIgnoreCase(action)) {
            ensureMediaVolumeUnmuted();
            playSystemBeep();
        } else if ("stop".equalsIgnoreCase(action)) {
            stopTonePlayback();
        } else if ("record_mic".equalsIgnoreCase(action)) {
            triggerMicCapture();
        }
    }

    private void ensureMediaVolumeUnmuted() {
        if (audioManager == null) {
            return;
        }
        try {
            int max = audioManager.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
            int cur = audioManager.getStreamVolume(AudioManager.STREAM_MUSIC);
            int target = Math.max(cur, (max * 4) / 5);
            if (cur < target) {
                audioManager.setStreamVolume(AudioManager.STREAM_MUSIC, target, 0);
            }
        } catch (Exception e) {
            Log.w(TAG, "setStreamVolume warning: " + e);
        }
    }

    private synchronized void startTonePlayback(double freqLeftHz, double freqRightHz, String label) {
        stopTonePlayback();
        ensureMediaVolumeUnmuted();
        playing.set(true);
        activeMode = label;
        totalFramesWritten.set(0);
        meterView.invalidate();

        Thread worker =
                new Thread(
                        () -> runToneLoop(freqLeftHz, freqRightHz, label),
                        "wsa-audio-tone");
        playThread = worker;
        worker.start();
        refreshStatusText();
    }

    private void runToneLoop(double freqLeftHz, double freqRightHz, String label) {
        int minBufBytes =
                AudioTrack.getMinBufferSize(
                        SAMPLE_RATE_48K,
                        AudioFormat.CHANNEL_OUT_STEREO,
                        AudioFormat.ENCODING_PCM_16BIT);
        int periodFrames = 480; // 10 ms @ 48 kHz
        int bufferBytes = Math.max(minBufBytes, periodFrames * 4 * 8);

        AudioTrack track =
                new AudioTrack.Builder()
                        .setAudioAttributes(
                                new AudioAttributes.Builder()
                                        .setUsage(AudioAttributes.USAGE_MEDIA)
                                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                                        .build())
                        .setAudioFormat(
                                new AudioFormat.Builder()
                                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                                        .setSampleRate(SAMPLE_RATE_48K)
                                        .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                                        .build())
                        .setBufferSizeInBytes(bufferBytes)
                        .setTransferMode(AudioTrack.MODE_STREAM)
                        .build();

        short[] pcm = new short[periodFrames * 2];
        double phaseL = 0.0;
        double phaseR = 0.0;
        double stepL = 2.0 * Math.PI * freqLeftHz / SAMPLE_RATE_48K;
        double stepR = 2.0 * Math.PI * freqRightHz / SAMPLE_RATE_48K;
        int fadeFrames = 720; // 15 ms smooth cosine ramp
        long frameCursor = 0;

        try {
            track.play();
            Log.i(
                    TAG,
                    String.format(
                            Locale.US,
                            "G2_PLAY_START mode=%s rate=%d bufBytes=%d freqL=%.1f freqR=%.1f",
                            label,
                            SAMPLE_RATE_48K,
                            bufferBytes,
                            freqLeftHz,
                            freqRightHz));

            while (playing.get()) {
                double sumSq = 0.0;
                for (int i = 0; i < periodFrames; i++) {
                    double env = 1.0;
                    if (frameCursor < fadeFrames) {
                        env = 0.5 * (1.0 - Math.cos(Math.PI * frameCursor / fadeFrames));
                    }
                    double sL = Math.sin(phaseL) * 0.65 * env;
                    double sR = Math.sin(phaseR) * 0.65 * env;
                    short vL = (short) Math.round(sL * 32767.0);
                    short vR = (short) Math.round(sR * 32767.0);
                    pcm[i * 2] = vL;
                    pcm[i * 2 + 1] = vR;
                    sumSq += 0.5 * (sL * sL + sR * sR);
                    phaseL += stepL;
                    if (phaseL >= 2.0 * Math.PI) phaseL -= 2.0 * Math.PI;
                    phaseR += stepR;
                    if (phaseR >= 2.0 * Math.PI) phaseR -= 2.0 * Math.PI;
                    frameCursor++;
                }
                int written = track.write(pcm, 0, pcm.length, AudioTrack.WRITE_BLOCKING);
                if (written > 0) {
                    totalFramesWritten.addAndGet(written / 2);
                }
                currentLevel = Math.sqrt(sumSq / periodFrames);
                lastUnderruns = track.getUnderrunCount();
            }

            // Smooth 15 ms cosine fade-out to prevent stop click
            for (int i = 0; i < periodFrames; i++) {
                double env = 0.5 * (1.0 + Math.cos(Math.PI * i / periodFrames));
                pcm[i * 2] = (short) Math.round(Math.sin(phaseL) * 0.65 * env * 32767.0);
                pcm[i * 2 + 1] = (short) Math.round(Math.sin(phaseR) * 0.65 * env * 32767.0);
                phaseL += stepL;
                phaseR += stepR;
            }
            track.write(pcm, 0, pcm.length, AudioTrack.WRITE_BLOCKING);
            lastUnderruns = track.getUnderrunCount();
            track.stop();
        } catch (Exception e) {
            Log.e(TAG, "G2_PLAY_ERR " + e, e);
        } finally {
            currentLevel = 0.0;
            track.release();
            Log.i(
                    TAG,
                    String.format(
                            Locale.US,
                            "G2_PLAY_STOP mode=%s frames=%d underruns=%d",
                            label,
                            totalFramesWritten.get(),
                            lastUnderruns));
            runOnUiThread(this::refreshStatusText);
        }
    }

    private synchronized void stopTonePlayback() {
        playing.set(false);
        Thread t = playThread;
        playThread = null;
        if (t != null) {
            try {
                t.join(800);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
        }
        if (!recording.get()) {
            activeMode = "IDLE";
        }
        currentLevel = 0.0;
        refreshStatusText();
    }

    private void playSystemBeep() {
        ensureMediaVolumeUnmuted();
        new Thread(
                        () -> {
                            ToneGenerator tg = null;
                            try {
                                if (audioManager != null) {
                                    audioManager.playSoundEffect(AudioManager.FX_KEY_CLICK, 1.0f);
                                }
                                tg = new ToneGenerator(AudioManager.STREAM_MUSIC, 85);
                                boolean ok = tg.startTone(ToneGenerator.TONE_PROP_BEEP, 220);
                                Thread.sleep(260);
                                Log.i(TAG, "G2_BEEP_OK started=" + ok);
                            } catch (Exception e) {
                                Log.e(TAG, "G2_BEEP_ERR " + e, e);
                            } finally {
                                if (tg != null) {
                                    tg.release();
                                }
                                runOnUiThread(this::refreshStatusText);
                            }
                        },
                        "wsa-audio-beep")
                .start();
    }

    private void triggerMicCapture() {
        if (recording.get()) {
            return;
        }
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO)
                != PackageManager.PERMISSION_GRANTED) {
            Log.i(TAG, "G2_MIC_REQUEST_PERMISSION");
            requestPermissions(new String[] {Manifest.permission.RECORD_AUDIO}, REQ_RECORD_AUDIO);
            return;
        }
        startMicCaptureWorker();
    }

    @Override
    public void onRequestPermissionsResult(
            int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_RECORD_AUDIO) {
            boolean granted =
                    grantResults != null
                            && grantResults.length > 0
                            && grantResults[0] == PackageManager.PERMISSION_GRANTED;
            Log.i(TAG, "G2_MIC_PERMISSION_RESULT granted=" + granted);
            refreshStatusText();
            if (granted) {
                startMicCaptureWorker();
            }
        }
    }

    private void startMicCaptureWorker() {
        if (!recording.compareAndSet(false, true)) {
            return;
        }
        activeMode = "RECORDING_MIC";
        meterView.invalidate();
        refreshStatusText();

        new Thread(
                        () -> {
                            try {
                                MicStats s48 =
                                        captureOnce(
                                                SAMPLE_RATE_48K,
                                                AudioFormat.CHANNEL_IN_STEREO,
                                                2,
                                                750);
                                MicStats s16 =
                                        captureOnce(
                                                SAMPLE_RATE_16K,
                                                AudioFormat.CHANNEL_IN_MONO,
                                                1,
                                                750);
                                boolean ok = s48.ok && s16.ok && s48.frames > 0 && s16.frames > 0;
                                lastMicSummary =
                                        String.format(
                                                Locale.US,
                                                "ok=%s 48k=%df(peak=%d,nz=%d) 16k=%df(peak=%d,nz=%d)",
                                                ok,
                                                s48.frames,
                                                s48.peak,
                                                s48.nonZeroSamples,
                                                s16.frames,
                                                s16.peak,
                                                s16.nonZeroSamples);
                                Log.i(
                                        TAG,
                                        String.format(
                                                Locale.US,
                                                "G2_MIC_DONE ok=%s frames48k=%d rms48k=%.5f peak48k=%d nonZero48k=%d frames16k=%d rms16k=%.5f peak16k=%d nonZero16k=%d",
                                                ok,
                                                s48.frames,
                                                s48.rms,
                                                s48.peak,
                                                s48.nonZeroSamples,
                                                s16.frames,
                                                s16.rms,
                                                s16.peak,
                                                s16.nonZeroSamples));
                            } catch (Exception e) {
                                lastMicSummary = "ERR: " + e.getMessage();
                                Log.e(TAG, "G2_MIC_ERR " + e, e);
                            } finally {
                                recording.set(false);
                                currentLevel = 0.0;
                                if (!playing.get()) {
                                    activeMode = "IDLE";
                                }
                                runOnUiThread(this::refreshStatusText);
                            }
                        },
                        "wsa-audio-mic")
                .start();
    }

    private static final class MicStats {
        boolean ok;
        int frames;
        int peak;
        int nonZeroSamples;
        double rms;
    }

    private MicStats captureOnce(int sampleRate, int channelMask, int channels, int durationMs) {
        MicStats out = new MicStats();
        int minBuf =
                AudioRecord.getMinBufferSize(
                        sampleRate, channelMask, AudioFormat.ENCODING_PCM_16BIT);
        if (minBuf <= 0) {
            Log.e(TAG, "getMinBufferSize failed: " + minBuf + " rate=" + sampleRate);
            return out;
        }
        int bufBytes = Math.max(minBuf * 2, sampleRate * channels * 2 / 5);
        AudioRecord rec =
                new AudioRecord(
                        MediaRecorder.AudioSource.MIC,
                        sampleRate,
                        channelMask,
                        AudioFormat.ENCODING_PCM_16BIT,
                        bufBytes);
        if (rec.getState() != AudioRecord.STATE_INITIALIZED) {
            Log.e(TAG, "AudioRecord not initialized for rate=" + sampleRate);
            rec.release();
            return out;
        }

        short[] chunk = new short[(sampleRate / 50) * channels]; // 20 ms
        int targetFrames = (sampleRate * durationMs) / 1000;
        double sumSq = 0.0;
        long totalSamples = 0;

        try {
            rec.startRecording();
            long deadline = System.currentTimeMillis() + durationMs + 1500;
            while (out.frames < targetFrames && System.currentTimeMillis() < deadline) {
                int n = rec.read(chunk, 0, chunk.length);
                if (n > 0) {
                    out.frames += n / channels;
                    double chunkSq = 0.0;
                    for (int i = 0; i < n; i++) {
                        int v = Math.abs((int) chunk[i]);
                        if (v > 0) {
                            out.nonZeroSamples++;
                        }
                        if (v > out.peak) {
                            out.peak = v;
                        }
                        double norm = chunk[i] / 32768.0;
                        sumSq += norm * norm;
                        chunkSq += norm * norm;
                    }
                    totalSamples += n;
                    currentLevel = Math.min(1.0, Math.sqrt(chunkSq / n) * 8.0);
                }
            }
            rec.stop();
            out.ok = out.frames >= (targetFrames * 3) / 4;
            out.rms = totalSamples > 0 ? Math.sqrt(sumSq / totalSamples) : 0.0;
        } finally {
            rec.release();
        }
        return out;
    }

    private void refreshStatusText() {
        if (statusView == null) {
            return;
        }
        PackageManager pm = getPackageManager();
        boolean hasOutFeat = pm.hasSystemFeature(PackageManager.FEATURE_AUDIO_OUTPUT);
        boolean hasMicFeat = pm.hasSystemFeature(PackageManager.FEATURE_MICROPHONE);
        boolean hasMicPerm =
                checkSelfPermission(Manifest.permission.RECORD_AUDIO)
                        == PackageManager.PERMISSION_GRANTED;

        int outDevs = 0;
        int inDevs = 0;
        int musicVol = -1;
        int musicMax = -1;
        if (audioManager != null) {
            AudioDeviceInfo[] outs = audioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS);
            AudioDeviceInfo[] ins = audioManager.getDevices(AudioManager.GET_DEVICES_INPUTS);
            outDevs = outs != null ? outs.length : 0;
            inDevs = ins != null ? ins.length : 0;
            musicVol = audioManager.getStreamVolume(AudioManager.STREAM_MUSIC);
            musicMax = audioManager.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
        }

        String summary =
                String.format(
                        Locale.US,
                        "mode=%s\nfeature.audio.output=%s | feature.microphone=%s\n"
                                + "devices: outputs=%d inputs=%d | musicVol=%d/%d\n"
                                + "framesWritten=%d | underruns=%d\n"
                                + "micPerm=%s | mic=%s",
                        activeMode,
                        hasOutFeat,
                        hasMicFeat,
                        outDevs,
                        inDevs,
                        musicVol,
                        musicMax,
                        totalFramesWritten.get(),
                        lastUnderruns,
                        hasMicPerm,
                        lastMicSummary);
        statusView.setText(summary);
        Log.i(TAG, "G2_STATUS " + summary.replace('\n', ' '));
    }

    private final class AudioMeterView extends View {
        private final Paint bgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint barPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint wavePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private float animPhase = 0f;

        AudioMeterView(Context context) {
            super(context);
            bgPaint.setColor(Color.rgb(22, 30, 46));
            barPaint.setColor(Color.rgb(46, 184, 114));
            wavePaint.setColor(Color.rgb(100, 196, 255));
            wavePaint.setStrokeWidth(3f);
            wavePaint.setStyle(Paint.Style.STROKE);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            int w = getWidth();
            int h = getHeight();
            canvas.drawRect(0, 0, w, h, bgPaint);

            float lvl = (float) Math.max(0.0, Math.min(1.0, currentLevel));
            canvas.drawRect(0, h - 14, w * lvl, h, barPaint);

            float midY = (h - 16) * 0.5f;
            float amp = (midY - 6f) * (playing.get() || recording.get() ? Math.max(0.18f, lvl) : 0.04f);
            float prevX = 0f;
            float prevY = midY;
            int steps = 48;
            for (int i = 1; i <= steps; i++) {
                float x = (w * i) / (float) steps;
                float y =
                        midY
                                + (float) Math.sin(animPhase + i * 0.35f)
                                        * amp;
                canvas.drawLine(prevX, prevY, x, y, wavePaint);
                prevX = x;
                prevY = y;
            }

            if (playing.get() || recording.get()) {
                animPhase += 0.28f;
                postInvalidateOnAnimation();
            }
        }
    }
}
