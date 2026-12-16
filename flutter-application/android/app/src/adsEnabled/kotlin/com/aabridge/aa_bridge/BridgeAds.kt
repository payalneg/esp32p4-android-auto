package com.aabridge.aa_bridge

import android.content.Context
import android.view.View
import android.widget.FrameLayout
import com.google.android.gms.ads.AdListener
import com.google.android.gms.ads.AdRequest
import com.google.android.gms.ads.AdSize
import com.google.android.gms.ads.AdView
import com.google.android.gms.ads.LoadAdError
import com.google.android.gms.ads.MobileAds
import com.google.android.ump.ConsentInformation
import com.google.android.ump.ConsentRequestParameters
import com.google.android.ump.UserMessagingPlatform
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodChannel
import io.flutter.plugin.common.StandardMessageCodec
import io.flutter.plugin.platform.PlatformView
import io.flutter.plugin.platform.PlatformViewFactory

object BridgeAds {
    private const val CHANNEL = "vesc.display/ads"
    private const val BANNER = "vesc.display/banner"

    fun register(activity: MainActivity, engine: FlutterEngine) {
        val channel = MethodChannel(engine.dartExecutor.binaryMessenger, CHANNEL)
        val consent = UserMessagingPlatform.getConsentInformation(activity)
        var initialized = false
        var waiting = false

        fun respond(result: MethodChannel.Result) {
            val options = consent.privacyOptionsRequirementStatus ==
                ConsentInformation.PrivacyOptionsRequirementStatus.REQUIRED
            val allowed = consent.canRequestAds() && !activity.isFinishing && !activity.isDestroyed
            val state = mapOf("eligible" to allowed, "privacyOptions" to options)
            if (allowed && !initialized) {
                initialized = true
                MobileAds.initialize(activity) {
                    activity.runOnUiThread { result.success(state) }
                }
            } else {
                result.success(state)
            }
        }

        channel.setMethodCallHandler { call, result ->
            when (call.method) {
                "prepare" -> {
                    if (waiting || activity.isFinishing || activity.isDestroyed) {
                        result.success(null)
                    } else {
                        waiting = true
                        consent.requestConsentInfoUpdate(
                            activity,
                            ConsentRequestParameters.Builder().build(),
                            {
                                if (activity.isFinishing || activity.isDestroyed) {
                                    waiting = false
                                    result.success(null)
                                } else {
                                    UserMessagingPlatform.loadAndShowConsentFormIfRequired(activity) {
                                        waiting = false
                                        respond(result)
                                    }
                                }
                            },
                            {
                                waiting = false
                                respond(result)
                            },
                        )
                    }
                }
                "privacy" -> {
                    UserMessagingPlatform.showPrivacyOptionsForm(activity) { respond(result) }
                }
                else -> result.notImplemented()
            }
        }

        engine.platformViewsController.registry.registerViewFactory(
            BANNER,
            object : PlatformViewFactory(StandardMessageCodec.INSTANCE) {
                override fun create(context: Context, viewId: Int, args: Any?): PlatformView {
                    val frame = FrameLayout(context)
                    val banner = if (initialized && consent.canRequestAds()) {
                        AdView(activity).apply {
                            setAdSize(AdSize.BANNER)
                            adUnitId = activity.getString(R.string.vesc_admob_banner_id)
                            adListener = object : AdListener() {
                                override fun onAdFailedToLoad(error: LoadAdError) {
                                    channel.invokeMethod("bannerUnavailable", viewId)
                                }
                            }
                            frame.addView(this)
                            loadAd(AdRequest.Builder().build())
                        }
                    } else null
                    return object : PlatformView {
                        override fun getView(): View = frame
                        override fun dispose() { banner?.destroy() }
                    }
                }
            },
        )
    }
}
