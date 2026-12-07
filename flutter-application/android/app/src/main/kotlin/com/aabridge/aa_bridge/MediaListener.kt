package com.aabridge.aa_bridge

import android.content.ComponentName
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Matrix
import android.graphics.Paint
import android.media.MediaMetadata
import android.media.session.MediaController
import android.media.session.MediaSessionManager
import android.media.session.PlaybackState
import android.os.Handler
import android.os.Looper
import android.view.KeyEvent
import io.flutter.plugin.common.EventChannel
import java.io.ByteArrayOutputStream

/**
 * Reads metadata from the currently-active MediaSession and forwards
 * snapshots over an EventChannel. Requires the NotificationListener permission
 * since MediaSessionManager.getActiveSessions checks the same gate.
 */
object MediaListener {
    private var controllers: List<MediaController> = emptyList()
    private var sink: EventChannel.EventSink? = null
    private val main = Handler(Looper.getMainLooper())
    private var ticker: Runnable? = null
    private var lastSourcePackage: String? = null
    private var linkConnected = false
    private var attached = false
    // True once we've already pushed a fully-empty snapshot. Stops the
    // 1 Hz ticker from continually emitting "" / "" / "", which would
    // overwrite anything the test panel (or another producer) sent
    // directly through BleService.sendMedia. We still want a *single*
    // empty push when a real session ends, so the head unit clears
    // itself — that's why we don't drop empties unconditionally.
    private var lastWasEmpty = false
    // Cache key for the last album-art bitmap sent over the EventChannel so
    // the 1 Hz playback ticker never re-encodes or re-ships an unchanged cover.
    private var lastArtKey: String? = null
    private var lastArtSent = false

    fun streamHandler(ctx: Context): EventChannel.StreamHandler =
        object : EventChannel.StreamHandler {
            override fun onListen(arguments: Any?, events: EventChannel.EventSink?) {
                sink = events
                lastWasEmpty = false
                lastArtKey = null
                lastArtSent = false
                if (linkConnected) attach(ctx)
            }
            override fun onCancel(arguments: Any?) {
                sink = null
                stopTicker()
                detach()
            }
        }

    // The service can live for days waiting for the head unit. Do not run
    // a 1 Hz ticker, render artwork or observe players during that wait.
    fun setLinkConnected(ctx: Context, connected: Boolean) {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            main.post { setLinkConnected(ctx, connected) }
            return
        }
        linkConnected = connected
        if (connected && sink != null) {
            if (!attached) {
                lastWasEmpty = false
                attach(ctx) // Sends the current player/cover immediately.
            }
        } else {
            stopTicker()
            detach()
        }
    }

    fun control(ctx: Context, cmd: String) {
        val c = activeController() ?: return
        when (cmd) {
            "play" -> c.transportControls.play()
            "pause" -> c.transportControls.pause()
            "next" -> c.transportControls.skipToNext()
            "prev" -> c.transportControls.skipToPrevious()
            else -> {}
        }
    }

    private fun activeController(): MediaController? =
        controllers.firstOrNull {
            it.playbackState?.state == PlaybackState.STATE_PLAYING
        } ?: controllers.firstOrNull()

    // Kept so detach() can unregister. The listener outlives attach(), and the
    // system holds it until removed — without this, every listener-service
    // reconnect (attach → detach → attach) left the previous one registered and
    // still pushing snapshots.
    private var sessionManager: MediaSessionManager? = null
    private var sessionsListener: MediaSessionManager.OnActiveSessionsChangedListener? = null

    private fun attach(ctx: Context) {
        if (attached) return
        attached = true
        val msm = ctx.getSystemService(Context.MEDIA_SESSION_SERVICE) as MediaSessionManager
        sessionManager = msm
        val cn = ComponentName(ctx, NotifListener::class.java)
        try {
            controllers = msm.getActiveSessions(cn)
            controllers.forEach { it.registerCallback(callback) }
        } catch (_: SecurityException) {
            controllers = emptyList()
        }
        val listener = MediaSessionManager.OnActiveSessionsChangedListener { list ->
            controllers.forEach { it.unregisterCallback(callback) }
            controllers = list ?: emptyList()
            controllers.forEach { it.registerCallback(callback) }
            pushSnapshot()
        }
        sessionsListener = listener
        msm.addOnActiveSessionsChangedListener(listener, cn)
        lastArtKey = null
        lastArtSent = false
        pushSnapshot()
    }

    private fun detach() {
        attached = false
        lastArtKey = null
        lastArtSent = false
        sessionsListener?.let { listener ->
            try {
                sessionManager?.removeOnActiveSessionsChangedListener(listener)
            } catch (_: Exception) {}
        }
        sessionsListener = null
        sessionManager = null
        controllers.forEach { it.unregisterCallback(callback) }
        controllers = emptyList()
    }

    private val callback = object : MediaController.Callback() {
        override fun onMetadataChanged(metadata: MediaMetadata?) = pushSnapshot()
        override fun onPlaybackStateChanged(state: PlaybackState?) = pushSnapshot()
        override fun onSessionDestroyed() = pushSnapshot()
    }

    private fun ensureTicker() {
        if (ticker != null) return
        ticker = object : Runnable {
            override fun run() {
                pushSnapshot()
                if (ticker != null) {
                    main.postDelayed(this, 1000)
                }
            }
        }.also { main.postDelayed(it, 1000) }
    }

    private fun stopTicker() {
        ticker?.let { main.removeCallbacks(it) }
        ticker = null
    }

    private fun pushSnapshot() {
        val s = sink ?: return
        val c = activeController()
        if (c == null) {
            stopTicker()
            lastArtKey = null
            lastArtSent = false
            // Push exactly one empty snapshot per "no session" transition.
            // Subsequent ticker runs while nothing's playing stay silent
            // so they don't clobber data fed in via the test panel /
            // direct BleService.sendMedia.
            if (!lastWasEmpty) {
                s.success(emptySnapshot())
                lastWasEmpty = true
            }
            return
        }
        lastWasEmpty = false
        val md = c.metadata
        val ps = c.playbackState
        val title = md?.getString(MediaMetadata.METADATA_KEY_TITLE) ?: ""
        val artist = md?.getString(MediaMetadata.METADATA_KEY_ARTIST) ?: ""
        val album = md?.getString(MediaMetadata.METADATA_KEY_ALBUM) ?: ""
        val dur = md?.getLong(MediaMetadata.METADATA_KEY_DURATION) ?: 0L
        val pos = ps?.position ?: 0L
        val playing = ps?.state == PlaybackState.STATE_PLAYING
        val srcPkg = c.packageName

        // Only run the 1 Hz position ticker while actually playing. When paused
        // or stopped, MediaController.Callback notifies us immediately on any
        // state, seek, or track change.
        if (playing) {
            ensureTicker()
        } else {
            stopTicker()
        }

        // Album art only when the bitmap actually changed, to keep the
        // snapshot ticker cheap (avoiding 1 Hz JPEG compression + EventChannel
        // transfer + Dart hashing).
        val bmp = md?.getBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART)
            ?: md?.getBitmap(MediaMetadata.METADATA_KEY_ART)
        val artKey = bmp?.let { "${it.generationId}:${it.width}x${it.height}" }
        val artUnchanged = lastArtSent && artKey == lastArtKey && srcPkg == lastSourcePackage
        val art: ByteArray? = if (artUnchanged) {
            null
        } else {
            lastArtKey = artKey
            lastArtSent = true
            bitmapToPng(bmp)
        }
        lastSourcePackage = srcPkg
        s.success(mapOf(
            "title" to title,
            "artist" to artist,
            "album" to album,
            "durationMs" to dur,
            "positionMs" to pos,
            "isPlaying" to playing,
            "sourceApp" to srcPkg,
            "albumArt" to art,
            "albumArtUnchanged" to artUnchanged,
        ))
    }

    private fun emptySnapshot() = mapOf(
        "title" to "", "artist" to "", "album" to "",
        "durationMs" to 0, "positionMs" to 0, "isPlaying" to false,
        "sourceApp" to "", "albumArt" to null,
    )

    private fun bitmapToPng(b: Bitmap?): ByteArray? {
        if (b == null) return null
        // Produce a 352×136 JPEG sized exactly for the head unit's
        // music tile. JPEG (q85) for photographic content runs ~4-5×
        // smaller than PNG, and the P4 has a hardware JPEG decoder so
        // the head unit blits it once into a RGB565 framebuffer
        // instead of re-decoding per frame. Dimensions are 8-aligned
        // (P4 JPEG hardware accepts 8-aligned input and rounds its
        // RGB565 output up to 16 internally — the head unit allocates
        // a 352×144 output buffer to absorb the rounding); lv_img
        // 350×135 crops the small overhang. No alpha needed — album
        // art is opaque.
        val dstW = 344
        val dstH = 136
        val out = Bitmap.createBitmap(dstW, dstH, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(out)
        val sx = dstW.toFloat() / b.width
        val sy = dstH.toFloat() / b.height
        val scale = if (sx > sy) sx else sy
        val drawnW = b.width  * scale
        val drawnH = b.height * scale
        val m = Matrix().apply {
            postScale(scale, scale)
            postTranslate((dstW - drawnW) / 2f, (dstH - drawnH) / 2f)
        }
        canvas.drawBitmap(b, m, Paint(Paint.FILTER_BITMAP_FLAG))
        val bytes = ByteArrayOutputStream()
        out.compress(Bitmap.CompressFormat.JPEG, 85, bytes)
        // Scratch bitmap, one per album-art push — release it now rather than
        // waiting on the GC. (Only `out`; `b` is the caller's.)
        out.recycle()
        return bytes.toByteArray()
    }

    // Helper for any future hardware-key relaying.
    @Suppress("unused")
    private fun keyEventDown(c: MediaController, key: Int) {
        c.dispatchMediaButtonEvent(KeyEvent(KeyEvent.ACTION_DOWN, key))
        c.dispatchMediaButtonEvent(KeyEvent(KeyEvent.ACTION_UP, key))
    }
}
