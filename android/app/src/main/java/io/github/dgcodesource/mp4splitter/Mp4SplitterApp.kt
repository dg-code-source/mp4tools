package io.github.dgcodesource.mp4splitter

import android.app.Application
import com.yausername.ffmpeg.FFmpeg
import com.yausername.youtubedl_android.YoutubeDL

class Mp4SplitterApp : Application() {
    companion object {
        @Volatile
        var ytDlReady: Boolean = false
            private set

        @Volatile
        var initError: String? = null
            private set
    }

    override fun onCreate() {
        super.onCreate()
        try {
            YoutubeDL.getInstance().init(this)
            FFmpeg.getInstance().init(this)
            ytDlReady = true
            initError = null
        } catch (t: Throwable) {
            ytDlReady = false
            initError = t.message ?: t::class.java.simpleName
        }
    }
}
