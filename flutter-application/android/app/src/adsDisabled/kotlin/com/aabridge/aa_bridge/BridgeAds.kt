package com.aabridge.aa_bridge

import io.flutter.embedding.engine.FlutterEngine

// The sideload and ad-free builds contain no advertising SDK.
object BridgeAds {
    fun register(activity: MainActivity, engine: FlutterEngine) = Unit
}
