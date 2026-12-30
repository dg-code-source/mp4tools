package io.github.dgcodesource.mp4splitter

import android.content.ContentValues
import android.content.Intent
import android.graphics.Color
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.provider.DocumentsContract
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.text.Editable
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.inputmethod.EditorInfo
import android.widget.AdapterView
import android.widget.ArrayAdapter
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.SeekBar
import android.widget.Spinner
import android.widget.TextView
import android.widget.VideoView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.appcompat.widget.SwitchCompat
import androidx.core.content.ContextCompat
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.lifecycle.lifecycleScope
import android.graphics.drawable.GradientDrawable
import com.google.android.material.button.MaterialButton
import com.google.android.material.card.MaterialCardView
import com.google.android.material.tabs.TabLayout
import com.yausername.youtubedl_android.YoutubeDL
import com.yausername.youtubedl_android.YoutubeDLRequest
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.util.Locale
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToLong

class MainActivity : AppCompatActivity() {

    private data class SegmentSpec(
        val reqStartMs: Double,
        val reqEndMs: Double,
        val startMs: Double,
        val endMs: Double,
        val startSnapMode: Int,
        val snapEndKf: Boolean,
        val checked: Boolean,
        val key: String,
        val pointIndexAfter: Int
    )

    private data class ExportedClip(
        var name: String,
        var uri: Uri?,
        val mimeType: String,
        val startMs: Double,
        val endMs: Double,
        val sizeBytes: Long,
        val savedLocation: String
    )

    private lateinit var statusBanner: TextView
    private lateinit var updateYtdlpBtn: MaterialButton
    private data class QualityOption(val label: String, val spec: String)

    private val videoQualities = listOf(
        QualityOption("Best (H.264, up to 1080p)", "bv*[vcodec^=avc1][ext=mp4]+ba[ext=m4a]/b[ext=mp4]/b"),
        QualityOption("Best incl. 4K (VP9 / AV1)", "bv*+ba/b"),
        QualityOption("1080p (H.264)", "bv*[vcodec^=avc1][height<=1080][ext=mp4]+ba[ext=m4a]/b[height<=1080][ext=mp4]/b[height<=1080]"),
        QualityOption("720p (H.264)", "bv*[vcodec^=avc1][height<=720][ext=mp4]+ba[ext=m4a]/b[height<=720][ext=mp4]/b[height<=720]"),
        QualityOption("480p (H.264)", "bv*[vcodec^=avc1][height<=480][ext=mp4]+ba[ext=m4a]/b[height<=480][ext=mp4]/b[height<=480]"),
        QualityOption("360p (H.264)", "bv*[vcodec^=avc1][height<=360][ext=mp4]+ba[ext=m4a]/b[height<=360][ext=mp4]/b[height<=360]")
    )

    private val mp3Qualities = listOf(
        QualityOption("Best VBR (~240 kbps)", "0"),
        QualityOption("320 kbps", "320K"),
        QualityOption("192 kbps", "192K"),
        QualityOption("128 kbps", "128K"),
        QualityOption("96 kbps", "96K")
    )

    private var activeVideoOptions: List<QualityOption> = videoQualities
    private var activeMp3Options: List<QualityOption> = mp3Qualities
    private var analyzedUrl: String? = null

    private lateinit var urlInput: EditText
    private lateinit var analyzeBtn: MaterialButton
    private lateinit var downloadBtn: MaterialButton
    private lateinit var analyzedInfoText: TextView
    private lateinit var dlFormatGroup: RadioGroup
    private lateinit var rbFormatMp3: RadioButton
    private lateinit var videoQualityRow: LinearLayout
    private lateinit var videoQualitySpinner: Spinner
    private lateinit var mp3QualityRow: LinearLayout
    private lateinit var mp3QualitySpinner: Spinner
    private lateinit var dlProgressWrap: LinearLayout
    private lateinit var dlProgressBar: ProgressBar
    private lateinit var dlProgressText: TextView
    private lateinit var cancelDlBtn: MaterialButton
    private lateinit var pickFileBtn: MaterialButton

    private lateinit var previewCard: MaterialCardView
    private lateinit var fileNameText: TextView
    private lateinit var metaSummaryText: TextView
    private lateinit var videoView: VideoView
    private lateinit var audioOnlyLabel: TextView
    private lateinit var seekBar: SeekBar
    private lateinit var curTimeText: TextView
    private lateinit var durTimeText: TextView
    private lateinit var playPauseBtn: MaterialButton
    private lateinit var prevKfBtn: MaterialButton
    private lateinit var back1sBtn: MaterialButton
    private lateinit var fwd1sBtn: MaterialButton
    private lateinit var nextKfBtn: MaterialButton
    private lateinit var kfSnapSwitch: SwitchCompat

    private lateinit var controlsCard: MaterialCardView
    private lateinit var modeTabs: TabLayout
    private lateinit var panelPoints: LinearLayout
    private lateinit var panelRange: LinearLayout
    private lateinit var panelEqual: LinearLayout
    private lateinit var addPointBtn: MaterialButton
    private lateinit var clearPointsBtn: MaterialButton
    private lateinit var typeSplitInput: EditText
    private lateinit var addTypedPointBtn: MaterialButton
    private lateinit var typedSplitPreview: TextView
    private lateinit var typedAltBtn: MaterialButton
    private lateinit var rangeStartText: TextView
    private lateinit var rangeEndText: TextView
    private lateinit var setStartBtn: MaterialButton
    private lateinit var setEndBtn: MaterialButton
    private lateinit var snapEndCheck: CheckBox
    private lateinit var rangeResolvedText: TextView
    private lateinit var equalModeGroup: RadioGroup
    private lateinit var rbByCount: RadioButton
    private lateinit var equalValueInput: EditText
    private lateinit var generateEqualBtn: MaterialButton
    private lateinit var quickChipsRow: LinearLayout
    private lateinit var segmentSection: LinearLayout
    private lateinit var segmentSummaryText: TextView
    private lateinit var segmentListContainer: LinearLayout
    private lateinit var splitExportBtn: MaterialButton
    private lateinit var splitProgressBar: ProgressBar

    private lateinit var resultsCard: MaterialCardView
    private lateinit var saveAllFolderBtn: MaterialButton
    private lateinit var resultsSummaryText: TextView
    private lateinit var resultsListContainer: LinearLayout

    private val exportedClips = mutableListOf<ExportedClip>()
    private var pendingSaveClip: ExportedClip? = null

    private var activeFile: File? = null
    private var activeDisplayName: String = "video.mp4"
    private var durationMs: Double = 0.0
    private var hasVideo: Boolean = true
    private var keyframesMs: DoubleArray = DoubleArray(0)
    private var splitMode: Int = 0 // 0=points, 1=range, 2=equal
    private val splitPointsMs = mutableListOf<Double>()
    private val excludedKeys = mutableSetOf<String>()
    private var rangeStartMs: Double = 0.0
    private var rangeEndMs: Double = 0.0
    private var isDownloading: Boolean = false
    private var activeProcessId: String? = null
    private var isScrubbing: Boolean = false

    private val handler = Handler(Looper.getMainLooper())
    private val uiTicker = object : Runnable {
        override fun run() {
            if (activeFile != null && !isScrubbing && videoView.isPlaying) {
                val pos = videoView.currentPosition.coerceAtLeast(0)
                seekBar.progress = pos
                curTimeText.text = formatTime(pos.toDouble())
            }
            if (activeFile != null && videoView.isPlaying) {
                playPauseBtn.text = "Pause"
                handler.postDelayed(this, 150)
            } else {
                playPauseBtn.text = "Play"
            }
        }
    }

    private val pickDocument = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            importContentUri(uri)
        }
    }

    private val saveVideoDoc = registerForActivityResult(ActivityResultContracts.CreateDocument("video/mp4")) { uri ->
        val clip = pendingSaveClip
        pendingSaveClip = null
        if (uri != null && clip != null) {
            copyClipToTargetUri(clip, uri)
        }
    }

    private val saveAudioDoc = registerForActivityResult(ActivityResultContracts.CreateDocument("audio/mpeg")) { uri ->
        val clip = pendingSaveClip
        pendingSaveClip = null
        if (uri != null && clip != null) {
            copyClipToTargetUri(clip, uri)
        }
    }

    private val pickOutputFolder = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { treeUri ->
        if (treeUri != null) {
            saveAllClipsToFolder(treeUri)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)
        val rootContent = findViewById<View>(R.id.rootContent)
        val basePad = resources.getDimensionPixelSize(R.dimen.screen_pad)
        ViewCompat.setOnApplyWindowInsetsListener(rootContent) { v, insets ->
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            v.setPadding(basePad + bars.left, basePad + bars.top, basePad + bars.right, basePad + bars.bottom)
            insets
        }
        bindViews()
        wireListeners()
        renderQuickChips()

        val initErr = Mp4SplitterApp.initError
        if (initErr != null) {
            showBanner("yt-dlp init warning: $initErr (local MP4 splitting still works)", BannerType.WARN)
        }

        handleIncomingIntent(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        handleIncomingIntent(intent)
    }

    override fun onDestroy() {
        handler.removeCallbacks(uiTicker)
        activeProcessId?.let { id ->
            runCatching { YoutubeDL.getInstance().destroyProcessById(id) }
        }
        Mp4SplitNative.close()
        super.onDestroy()
    }

    private fun bindViews() {
        statusBanner = findViewById(R.id.statusBanner)
        updateYtdlpBtn = findViewById(R.id.updateYtdlpBtn)
        urlInput = findViewById(R.id.urlInput)
        analyzeBtn = findViewById(R.id.analyzeBtn)
        downloadBtn = findViewById(R.id.downloadBtn)
        analyzedInfoText = findViewById(R.id.analyzedInfoText)
        dlFormatGroup = findViewById(R.id.dlFormatGroup)
        rbFormatMp3 = findViewById(R.id.rbFormatMp3)
        videoQualityRow = findViewById(R.id.videoQualityRow)
        videoQualitySpinner = findViewById(R.id.videoQualitySpinner)
        mp3QualityRow = findViewById(R.id.mp3QualityRow)
        mp3QualitySpinner = findViewById(R.id.mp3QualitySpinner)
        dlProgressWrap = findViewById(R.id.dlProgressWrap)
        dlProgressBar = findViewById(R.id.dlProgressBar)
        dlProgressText = findViewById(R.id.dlProgressText)
        cancelDlBtn = findViewById(R.id.cancelDlBtn)
        pickFileBtn = findViewById(R.id.pickFileBtn)

        previewCard = findViewById(R.id.previewCard)
        fileNameText = findViewById(R.id.fileNameText)
        metaSummaryText = findViewById(R.id.metaSummaryText)
        videoView = findViewById(R.id.videoView)
        audioOnlyLabel = findViewById(R.id.audioOnlyLabel)
        seekBar = findViewById(R.id.seekBar)
        curTimeText = findViewById(R.id.curTimeText)
        durTimeText = findViewById(R.id.durTimeText)
        playPauseBtn = findViewById(R.id.playPauseBtn)
        prevKfBtn = findViewById(R.id.prevKfBtn)
        back1sBtn = findViewById(R.id.back1sBtn)
        fwd1sBtn = findViewById(R.id.fwd1sBtn)
        nextKfBtn = findViewById(R.id.nextKfBtn)
        kfSnapSwitch = findViewById(R.id.kfSnapSwitch)

        controlsCard = findViewById(R.id.controlsCard)
        modeTabs = findViewById(R.id.modeTabs)
        panelPoints = findViewById(R.id.panelPoints)
        panelRange = findViewById(R.id.panelRange)
        panelEqual = findViewById(R.id.panelEqual)
        addPointBtn = findViewById(R.id.addPointBtn)
        clearPointsBtn = findViewById(R.id.clearPointsBtn)
        typeSplitInput = findViewById(R.id.typeSplitInput)
        addTypedPointBtn = findViewById(R.id.addTypedPointBtn)
        typedSplitPreview = findViewById(R.id.typedSplitPreview)
        typedAltBtn = findViewById(R.id.typedAltBtn)
        rangeStartText = findViewById(R.id.rangeStartText)
        rangeEndText = findViewById(R.id.rangeEndText)
        setStartBtn = findViewById(R.id.setStartBtn)
        setEndBtn = findViewById(R.id.setEndBtn)
        snapEndCheck = findViewById(R.id.snapEndCheck)
        rangeResolvedText = findViewById(R.id.rangeResolvedText)
        equalModeGroup = findViewById(R.id.equalModeGroup)
        rbByCount = findViewById(R.id.rbByCount)
        equalValueInput = findViewById(R.id.equalValueInput)
        generateEqualBtn = findViewById(R.id.generateEqualBtn)
        quickChipsRow = findViewById(R.id.quickChipsRow)
        segmentSection = findViewById(R.id.segmentSection)
        segmentSummaryText = findViewById(R.id.segmentSummaryText)
        segmentListContainer = findViewById(R.id.segmentListContainer)
        splitExportBtn = findViewById(R.id.splitExportBtn)
        splitProgressBar = findViewById(R.id.splitProgressBar)

        resultsCard = findViewById(R.id.resultsCard)
        saveAllFolderBtn = findViewById(R.id.saveAllFolderBtn)
        resultsSummaryText = findViewById(R.id.resultsSummaryText)
        resultsListContainer = findViewById(R.id.resultsListContainer)

        setupQualitySpinners()
    }

    private fun setupQualitySpinners() {
        val prefs = getSharedPreferences("mp4splitter_prefs", MODE_PRIVATE)
        applyVideoOptions(videoQualities, prefs.getInt("video_quality_idx", 0))
        videoQualitySpinner.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
            override fun onItemSelected(parent: AdapterView<*>?, view: View?, pos: Int, id: Long) {
                if (analyzedUrl == null) prefs.edit().putInt("video_quality_idx", pos).apply()
            }
            override fun onNothingSelected(parent: AdapterView<*>?) {}
        }

        applyMp3Options(mp3Qualities, prefs.getInt("mp3_quality_idx", 0))
        mp3QualitySpinner.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
            override fun onItemSelected(parent: AdapterView<*>?, view: View?, pos: Int, id: Long) {
                if (analyzedUrl == null) prefs.edit().putInt("mp3_quality_idx", pos).apply()
            }
            override fun onNothingSelected(parent: AdapterView<*>?) {}
        }
    }

    private fun applyVideoOptions(options: List<QualityOption>, selectIdx: Int) {
        activeVideoOptions = options
        videoQualitySpinner.adapter = ArrayAdapter(
            this, android.R.layout.simple_spinner_item, options.map { it.label }
        ).apply { setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item) }
        videoQualitySpinner.setSelection(selectIdx.coerceIn(0, options.lastIndex))
    }

    private fun applyMp3Options(options: List<QualityOption>, selectIdx: Int) {
        activeMp3Options = options
        mp3QualitySpinner.adapter = ArrayAdapter(
            this, android.R.layout.simple_spinner_item, options.map { it.label }
        ).apply { setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item) }
        mp3QualitySpinner.setSelection(selectIdx.coerceIn(0, options.lastIndex))
    }

    private fun resetAnalyzedFormats() {
        if (analyzedUrl == null) return
        analyzedUrl = null
        analyzedInfoText.visibility = View.GONE
        val prefs = getSharedPreferences("mp4splitter_prefs", MODE_PRIVATE)
        applyVideoOptions(videoQualities, prefs.getInt("video_quality_idx", 0))
        applyMp3Options(mp3Qualities, prefs.getInt("mp3_quality_idx", 0))
    }

    private fun wireListeners() {
        updateYtdlpBtn.setOnClickListener { runUpdateYtDlp() }
        analyzeBtn.setOnClickListener { analyzeVideoUrl(urlInput.text.toString()) }
        downloadBtn.setOnClickListener { startUrlDownload(urlInput.text.toString()) }
        urlInput.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) {
                if (analyzedUrl != null && s?.toString()?.trim() != analyzedUrl) {
                    resetAnalyzedFormats()
                }
            }
        })
        dlFormatGroup.setOnCheckedChangeListener { _, _ ->
            val mp3 = rbFormatMp3.isChecked
            videoQualityRow.visibility = if (mp3) View.GONE else View.VISIBLE
            mp3QualityRow.visibility = if (mp3) View.VISIBLE else View.GONE
        }
        saveAllFolderBtn.setOnClickListener {
            if (exportedClips.isNotEmpty()) {
                pickOutputFolder.launch(null)
            }
        }
        urlInput.setOnEditorActionListener { _, actionId, _ ->
            if (actionId == EditorInfo.IME_ACTION_GO) {
                startUrlDownload(urlInput.text.toString())
                true
            } else {
                false
            }
        }
        cancelDlBtn.setOnClickListener {
            val pid = activeProcessId
            if (pid != null) {
                runCatching { YoutubeDL.getInstance().destroyProcessById(pid) }
                dlProgressText.text = "Cancelling..."
            }
        }
        pickFileBtn.setOnClickListener {
            pickDocument.launch(arrayOf("video/mp4", "video/quicktime", "audio/mp4", "video/*"))
        }

        videoView.setOnPreparedListener {
            if (hasVideo) videoView.seekTo(1)
        }
        videoView.setOnCompletionListener {
            playPauseBtn.text = "Play"
            handler.removeCallbacks(uiTicker)
        }
        videoView.setOnErrorListener { _, _, _ ->
            showBanner("Preview codec unsupported here, but lossless native splitting still works.", BannerType.WARN)
            true
        }

        playPauseBtn.setOnClickListener { togglePlayPause() }
        prevKfBtn.setOnClickListener { jumpKeyframe(-1) }
        nextKfBtn.setOnClickListener { jumpKeyframe(1) }
        back1sBtn.setOnClickListener { seekToMs(getCurrentMs() - 1000.0, kfSnapSwitch.isChecked) }
        fwd1sBtn.setOnClickListener { seekToMs(getCurrentMs() + 1000.0, kfSnapSwitch.isChecked) }

        seekBar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(sb: SeekBar?, progress: Int, fromUser: Boolean) {
                if (fromUser) {
                    curTimeText.text = formatTime(progress.toDouble())
                }
            }

            override fun onStartTrackingTouch(sb: SeekBar?) {
                isScrubbing = true
            }

            override fun onStopTrackingTouch(sb: SeekBar?) {
                isScrubbing = false
                if (sb != null) {
                    seekToMs(sb.progress.toDouble(), kfSnapSwitch.isChecked)
                }
            }
        })

        modeTabs.addOnTabSelectedListener(object : TabLayout.OnTabSelectedListener {
            override fun onTabSelected(tab: TabLayout.Tab) {
                splitMode = tab.position
                panelPoints.visibility = if (splitMode == 0) View.VISIBLE else View.GONE
                panelRange.visibility = if (splitMode == 1) View.VISIBLE else View.GONE
                panelEqual.visibility = if (splitMode == 2) View.VISIBLE else View.GONE
                updateSplitUi()
            }

            override fun onTabUnselected(tab: TabLayout.Tab) {}
            override fun onTabReselected(tab: TabLayout.Tab) {}
        })

        addPointBtn.setOnClickListener { addSplitPointAt(getCurrentMs()) }
        clearPointsBtn.setOnClickListener {
            splitPointsMs.clear()
            excludedKeys.clear()
            hideBanner()
            updateSplitUi()
        }
        typeSplitInput.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) {
                updateTypedPreview()
            }
        })
        typeSplitInput.setOnEditorActionListener { _, actionId, _ ->
            if (actionId == EditorInfo.IME_ACTION_DONE) {
                submitTypedSplitPoint()
                true
            } else {
                false
            }
        }
        addTypedPointBtn.setOnClickListener { submitTypedSplitPoint() }
        kfSnapSwitch.setOnCheckedChangeListener { _, _ ->
            updateTypedPreview()
            updateSplitUi()
        }

        setStartBtn.setOnClickListener {
            if (activeFile == null) return@setOnClickListener
            rangeStartMs = if (kfSnapSwitch.isChecked) {
                Mp4SplitNative.findKeyframeMs(getCurrentMs(), Mp4SplitNative.SNAP_FLOOR)
            } else {
                getCurrentMs()
            }
            updateSplitUi()
        }
        setEndBtn.setOnClickListener {
            if (activeFile == null) return@setOnClickListener
            rangeEndMs = if (snapEndCheck.isChecked) {
                Mp4SplitNative.findKeyframeMs(getCurrentMs(), Mp4SplitNative.SNAP_NEAREST)
            } else {
                getCurrentMs()
            }
            updateSplitUi()
        }
        snapEndCheck.setOnCheckedChangeListener { _, _ -> updateSplitUi() }

        equalModeGroup.setOnCheckedChangeListener { _, _ ->
            equalValueInput.setText(if (rbByCount.isChecked) "2" else "30")
            renderQuickChips()
        }
        generateEqualBtn.setOnClickListener { generateEqualParts() }

        splitExportBtn.setOnClickListener { runSplitAndExport() }
    }

    private fun handleIncomingIntent(intent: Intent?) {
        if (intent == null || intent.action != Intent.ACTION_SEND) return
        val mime = intent.type ?: return
        if (mime.startsWith("text/")) {
            val sharedText = intent.getStringExtra(Intent.EXTRA_TEXT) ?: return
            val urlMatch = Regex("""https?://\S+""").find(sharedText)?.value ?: sharedText.trim()
            urlInput.setText(urlMatch)
            showBanner("URL received — tap Analyze to list qualities or Download directly.", BannerType.OK)
        } else if (mime.startsWith("video/") || mime == "audio/mp4") {
            val streamUri = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                intent.getParcelableExtra(Intent.EXTRA_STREAM, Uri::class.java)
            } else {
                @Suppress("DEPRECATION")
                intent.getParcelableExtra(Intent.EXTRA_STREAM)
            }
            if (streamUri != null) {
                importContentUri(streamUri)
            }
        }
    }

    private fun runUpdateYtDlp() {
        if (!Mp4SplitterApp.ytDlReady) {
            showBanner("yt-dlp is not initialized: ${Mp4SplitterApp.initError}", BannerType.ERROR)
            return
        }
        updateYtdlpBtn.isEnabled = false
        showBanner("Updating yt-dlp...", BannerType.WARN)
        lifecycleScope.launch {
            val msg = withContext(Dispatchers.IO) {
                try {
                    val status = YoutubeDL.getInstance()
                        .updateYoutubeDL(applicationContext, YoutubeDL.UpdateChannel.STABLE)
                    when (status) {
                        YoutubeDL.UpdateStatus.DONE -> "yt-dlp updated successfully."
                        YoutubeDL.UpdateStatus.ALREADY_UP_TO_DATE -> "yt-dlp is already up to date."
                        else -> "yt-dlp update check finished."
                    }
                } catch (t: Throwable) {
                    "ERROR:${t.message ?: t::class.java.simpleName}"
                }
            }
            updateYtdlpBtn.isEnabled = true
            if (msg.startsWith("ERROR:")) {
                showBanner("Update failed: ${msg.removePrefix("ERROR:")}", BannerType.ERROR)
            } else {
                showBanner(msg, BannerType.OK)
            }
        }
    }

    private data class AnalyzedResult(
        val title: String,
        val uploader: String,
        val durationSec: Double,
        val videoOptions: List<QualityOption>,
        val mp3Options: List<QualityOption>,
        val videoCount: Int,
        val audioCount: Int
    )

    private fun analyzeVideoUrl(rawUrl: String) {
        val url = rawUrl.trim()
        if (url.isEmpty() || (!url.startsWith("http://") && !url.startsWith("https://"))) {
            showBanner("Enter a valid http:// or https:// video URL first.", BannerType.WARN)
            return
        }
        if (!Mp4SplitterApp.ytDlReady) {
            showBanner("yt-dlp is not ready: ${Mp4SplitterApp.initError}", BannerType.ERROR)
            return
        }
        if (isDownloading) return

        isDownloading = true
        analyzeBtn.isEnabled = false
        downloadBtn.isEnabled = false
        dlProgressWrap.visibility = View.VISIBLE
        dlProgressBar.isIndeterminate = true
        dlProgressText.text = "Analyzing available formats..."
        hideBanner()

        val processId = "info_${System.currentTimeMillis()}"
        activeProcessId = processId

        lifecycleScope.launch {
            val result = withContext(Dispatchers.IO) {
                try {
                    val req = YoutubeDLRequest(url).apply {
                        addOption("--no-playlist")
                        addOption("--skip-download")
                        addOption("--no-warnings")
                        addOption("-J")
                    }
                    val resp = YoutubeDL.getInstance().execute(req, processId)
                    val out = resp.out
                    val startIdx = out.indexOf('{')
                    if (startIdx < 0) {
                        return@withContext Result.failure<AnalyzedResult>(
                            IllegalStateException("Could not parse video metadata JSON.")
                        )
                    }
                    Result.success(parseAnalyzedJson(JSONObject(out.substring(startIdx))))
                } catch (t: Throwable) {
                    Result.failure(t)
                }
            }

            isDownloading = false
            activeProcessId = null
            analyzeBtn.isEnabled = true
            downloadBtn.isEnabled = true
            dlProgressWrap.visibility = View.GONE

            result.onSuccess { info ->
                analyzedUrl = url
                val durStr = if (info.durationSec > 0) formatTime(info.durationSec * 1000.0) else "unknown duration"
                val byStr = if (info.uploader.isNotBlank()) " • ${info.uploader}" else ""
                analyzedInfoText.text =
                    "${info.title}\n$durStr$byStr • ${info.videoCount} video quality option(s), ${info.audioCount} audio stream(s)"
                analyzedInfoText.visibility = View.VISIBLE
                applyVideoOptions(info.videoOptions, 0)
                applyMp3Options(info.mp3Options, 0)
                showBanner("Found ${info.videoCount} video quality option(s) — pick one and tap Download.", BannerType.OK)
            }.onFailure { err ->
                showBanner("Analyze failed: ${err.message ?: err::class.java.simpleName}", BannerType.ERROR)
            }
        }
    }

    private fun parseAnalyzedJson(json: JSONObject): AnalyzedResult {
        val title = json.optString("title", "Video").ifBlank { "Video" }
        val uploader = json.optString("uploader", "")
        val durationSec = json.optDouble("duration", 0.0).takeIf { it.isFinite() && it > 0.0 } ?: 0.0
        val formats = json.optJSONArray("formats")

        var bestAudioBytes = 0L
        var bestAudioAnyBytes = 0L
        var audioStreamCount = 0

        data class VideoCandidate(
            val formatId: String,
            val height: Int,
            val fps: Int,
            val vcodecShort: String,
            val ext: String,
            val isAvc: Boolean,
            val hasAudio: Boolean,
            val estTotalBytes: Long,
            val score: Long
        )

        val candidates = mutableListOf<VideoCandidate>()

        if (formats != null) {
            // Pass 1: find best audio-only stream size estimate (prefer m4a)
            for (i in 0 until formats.length()) {
                val f = formats.optJSONObject(i) ?: continue
                val vcodec = f.optString("vcodec", "none")
                val acodec = f.optString("acodec", "none")
                val isAudioOnly = (vcodec == "none" || vcodec.isBlank()) && acodec != "none" && acodec.isNotBlank()
                if (!isAudioOnly) continue
                audioStreamCount++
                val ext = f.optString("ext", "")
                val abr = f.optDouble("abr", f.optDouble("tbr", 0.0)).takeIf { it.isFinite() } ?: 0.0
                val sz = estimateFormatBytes(f, abr, durationSec)
                if (ext == "m4a" && sz > bestAudioBytes) bestAudioBytes = sz
                if (sz > bestAudioAnyBytes) bestAudioAnyBytes = sz
            }
            if (bestAudioBytes == 0L) bestAudioBytes = bestAudioAnyBytes

            // Pass 2: collect real video formats
            for (i in 0 until formats.length()) {
                val f = formats.optJSONObject(i) ?: continue
                val vcodec = f.optString("vcodec", "none")
                val ext = f.optString("ext", "")
                val height = f.optInt("height", 0)
                if (vcodec == "none" || vcodec.isBlank() || height <= 0 || ext == "mhtml") continue

                val fid = f.optString("format_id", "")
                if (fid.isBlank()) continue
                val acodec = f.optString("acodec", "none")
                val hasAudio = acodec != "none" && acodec.isNotBlank()
                val fps = f.optDouble("fps", 0.0).takeIf { it.isFinite() && it > 0 }?.roundToLong()?.toInt() ?: 0
                val isAvc = vcodec.startsWith("avc1") || vcodec.startsWith("h264")
                val vcodecShort = when {
                    isAvc -> "H.264"
                    vcodec.startsWith("vp9") || vcodec.startsWith("vp09") -> "VP9"
                    vcodec.startsWith("av01") -> "AV1"
                    vcodec.startsWith("hev1") || vcodec.startsWith("hvc1") -> "HEVC"
                    else -> vcodec.substringBefore('.')
                }
                val tbr = f.optDouble("tbr", f.optDouble("vbr", 0.0)).takeIf { it.isFinite() } ?: 0.0
                val rawBytes = estimateFormatBytes(f, tbr, durationSec)
                val totalBytes = if (!hasAudio && rawBytes > 0) rawBytes + bestAudioBytes else rawBytes
                val score = (if (isAvc) 10_000_000_000L else 0L) +
                    (if (ext == "mp4") 1_000_000_000L else 0L) +
                    (if (hasAudio) 100_000_000L else 0L) +
                    (tbr * 1000).toLong()

                candidates.add(VideoCandidate(fid, height, fps, vcodecShort, ext, isAvc, hasAudio, totalBytes, score))
            }
        }

        // Deduplicate by (height, fps bucket, codec family) keeping highest score
        val grouped = candidates
            .groupBy { "${it.height}_${if (it.fps >= 45) 60 else 30}_${it.vcodecShort}" }
            .values
            .map { list -> list.maxBy { it.score } }
            .sortedWith(
                compareByDescending<VideoCandidate> { it.height }
                    .thenByDescending { it.fps }
                    .thenByDescending { it.isAvc }
            )

        val vOpts = mutableListOf<QualityOption>()
        vOpts.add(QualityOption("Best (H.264, up to 1080p)", "bv*[vcodec^=avc1][ext=mp4]+ba[ext=m4a]/b[ext=mp4]/b"))
        for (c in grouped) {
            val fpsTag = if (c.fps >= 45) "${c.fps}" else ""
            val sizeTag = if (c.estTotalBytes > 0) " • ~${formatBytes(c.estTotalBytes)}" else ""
            val label = "${c.height}p$fpsTag (${c.vcodecShort})$sizeTag"
            val spec = if (c.hasAudio) c.formatId else "${c.formatId}+ba[ext=m4a]/${c.formatId}+ba/${c.formatId}"
            vOpts.add(QualityOption(label, spec))
        }

        val mOpts = if (durationSec > 0) {
            listOf(
                QualityOption("Best VBR (~240 kbps, ~${formatBytes((durationSec * 240_000 / 8).toLong())})", "0"),
                QualityOption("320 kbps (~${formatBytes((durationSec * 320_000 / 8).toLong())})", "320K"),
                QualityOption("192 kbps (~${formatBytes((durationSec * 192_000 / 8).toLong())})", "192K"),
                QualityOption("128 kbps (~${formatBytes((durationSec * 128_000 / 8).toLong())})", "128K"),
                QualityOption("96 kbps (~${formatBytes((durationSec * 96_000 / 8).toLong())})", "96K")
            )
        } else {
            mp3Qualities
        }

        return AnalyzedResult(
            title = title,
            uploader = uploader,
            durationSec = durationSec,
            videoOptions = vOpts,
            mp3Options = mOpts,
            videoCount = grouped.size,
            audioCount = audioStreamCount
        )
    }

    private fun estimateFormatBytes(f: JSONObject, kbps: Double, durationSec: Double): Long {
        val exact = f.optLong("filesize", 0L)
        if (exact > 0L) return exact
        val approx = f.optLong("filesize_approx", 0L)
        if (approx > 0L) return approx
        if (kbps > 0.0 && durationSec > 0.0) return (kbps * 125.0 * durationSec).toLong()
        return 0L
    }

    private fun startUrlDownload(rawUrl: String) {
        val url = rawUrl.trim()
        if (url.isEmpty() || (!url.startsWith("http://") && !url.startsWith("https://"))) {
            showBanner("Enter a valid http:// or https:// video URL.", BannerType.WARN)
            return
        }
        if (!Mp4SplitterApp.ytDlReady) {
            showBanner("yt-dlp is not ready: ${Mp4SplitterApp.initError}", BannerType.ERROR)
            return
        }
        if (isDownloading) return

        val isMp3 = rbFormatMp3.isChecked
        isDownloading = true
        analyzeBtn.isEnabled = false
        downloadBtn.isEnabled = false
        pickFileBtn.isEnabled = false
        dlProgressWrap.visibility = View.VISIBLE
        dlProgressBar.isIndeterminate = true
        dlProgressBar.progress = 0
        dlProgressText.text = if (isMp3) "Starting yt-dlp (MP3)..." else "Starting yt-dlp (MP4)..."
        hideBanner()

        val processId = "dl_${System.currentTimeMillis()}"
        activeProcessId = processId

        lifecycleScope.launch {
            val result = withContext(Dispatchers.IO) {
                // Clean older download jobs to conserve phone storage
                cacheDir.listFiles()?.filter { it.name.startsWith("ytdl_job_") }?.forEach {
                    it.deleteRecursively()
                }
                val jobDir = File(cacheDir, "ytdl_job_${System.currentTimeMillis()}").apply { mkdirs() }
                try {
                    val req = YoutubeDLRequest(url).apply {
                        addOption("--no-playlist")
                        addOption("--no-mtime")
                        if (isMp3) {
                            val mp3Opt = activeMp3Options[mp3QualitySpinner.selectedItemPosition.coerceIn(0, activeMp3Options.lastIndex)]
                            addOption("-f", "bestaudio/best")
                            addOption("-x")
                            addOption("--audio-format", "mp3")
                            addOption("--audio-quality", mp3Opt.spec)
                        } else {
                            val vidOpt = activeVideoOptions[videoQualitySpinner.selectedItemPosition.coerceIn(0, activeVideoOptions.lastIndex)]
                            addOption("-f", vidOpt.spec)
                            addOption("--merge-output-format", "mp4")
                        }
                        addOption("-o", "${jobDir.absolutePath}/%(title).80s [%(id)s].%(ext)s")
                    }
                    YoutubeDL.getInstance().execute(req, processId) { progress, eta, line ->
                        runOnUiThread {
                            if (progress >= 0f) {
                                dlProgressBar.isIndeterminate = false
                                dlProgressBar.progress = progress.toInt().coerceIn(0, 100)
                                val etaText = if (eta > 0) " • ETA ${eta}s" else ""
                                dlProgressText.text = String.format(
                                    Locale.US, "%.1f%%%s", progress, etaText
                                )
                            } else {
                                dlProgressBar.isIndeterminate = true
                                dlProgressText.text = line.take(100)
                            }
                        }
                    }

                    val expectedExts = if (isMp3) {
                        setOf("mp3")
                    } else {
                        setOf("mp4", "m4a", "mov", "mkv")
                    }
                    val downloaded = jobDir.listFiles()
                        ?.filter { f ->
                            f.isFile && !f.name.endsWith(".part") && !f.name.endsWith(".ytdl") &&
                                f.extension.lowercase(Locale.US) in expectedExts
                        }
                        ?.maxByOrNull { it.length() }
                        ?: return@withContext Result.failure<File>(
                            IllegalStateException(
                                if (isMp3) "Download completed, but no MP3 file was produced."
                                else "Download completed, but no MP4 file was produced."
                            )
                        )
                    Result.success(downloaded)
                } catch (t: Throwable) {
                    Result.failure(t)
                }
            }

            isDownloading = false
            activeProcessId = null
            analyzeBtn.isEnabled = true
            downloadBtn.isEnabled = true
            pickFileBtn.isEnabled = true
            dlProgressWrap.visibility = View.GONE

            result.onSuccess { file ->
                if (isMp3) {
                    saveDownloadedMp3AndShow(file)
                } else {
                    showBanner("Downloaded ${file.name} (${formatBytes(file.length())}). Opening...", BannerType.OK)
                    openLocalFile(file, file.name)
                }
            }.onFailure { err ->
                showBanner("Download failed: ${err.message ?: err::class.java.simpleName}", BannerType.ERROR)
            }
        }
    }

    private fun saveDownloadedMp3AndShow(file: File) {
        lifecycleScope.launch {
            val saved = withContext(Dispatchers.IO) {
                try {
                    Result.success(saveClipToDevice(file, file.name, "audio/mpeg"))
                } catch (t: Throwable) {
                    Result.failure(t)
                }
            }
            saved.onSuccess { (uri, savedLoc) ->
                val clip = ExportedClip(
                    name = file.name,
                    uri = uri,
                    mimeType = "audio/mpeg",
                    startMs = 0.0,
                    endMs = 0.0,
                    sizeBytes = file.length(),
                    savedLocation = savedLoc
                )
                exportedClips.clear()
                exportedClips.add(clip)
                resultsCard.visibility = View.VISIBLE
                saveAllFolderBtn.visibility = View.GONE
                resultsSummaryText.text = "Saved MP3 audio to $savedLoc (ready to play, save, or share)"
                resultsListContainer.removeAllViews()
                renderClipCard(clip, isFullDownload = true)
                showBanner("Saved MP3: ${file.name} (${formatBytes(file.length())})", BannerType.OK)
            }.onFailure { err ->
                showBanner("Failed saving MP3: ${err.message}", BannerType.ERROR)
            }
        }
    }

    private fun importContentUri(uri: Uri) {
        val displayName = queryDisplayName(uri) ?: "video.mp4"
        showBanner("Loading $displayName...", BannerType.WARN)
        pickFileBtn.isEnabled = false
        lifecycleScope.launch {
            val result = withContext(Dispatchers.IO) {
                try {
                    val dst = File(cacheDir, "active_input.mp4")
                    contentResolver.openInputStream(uri)?.use { input ->
                        FileOutputStream(dst).use { output ->
                            input.copyTo(output, bufferSize = 65536)
                        }
                    } ?: return@withContext Result.failure<File>(
                        IllegalStateException("Could not open selected file.")
                    )
                    Result.success(dst)
                } catch (t: Throwable) {
                    Result.failure(t)
                }
            }
            pickFileBtn.isEnabled = true
            result.onSuccess { file ->
                openLocalFile(file, displayName)
            }.onFailure { err ->
                showBanner("Could not read file: ${err.message}", BannerType.ERROR)
            }
        }
    }

    private fun queryDisplayName(uri: Uri): String? {
        return runCatching {
            contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
                if (c.moveToFirst()) c.getString(0) else null
            }
        }.getOrNull()
    }

    private fun openLocalFile(file: File, displayName: String) {
        lifecycleScope.launch {
            val openRes = withContext(Dispatchers.IO) {
                val rc = Mp4SplitNative.open(file.absolutePath)
                if (rc != 0) {
                    Pair(rc, Mp4SplitNative.getLastError())
                } else {
                    Pair(0, Mp4SplitNative.getSummary())
                }
            }
            if (openRes.first != 0) {
                showBanner(openRes.second, BannerType.ERROR)
                return@launch
            }

            activeFile = file
            activeDisplayName = displayName
            durationMs = Mp4SplitNative.getDurationMs()
            hasVideo = Mp4SplitNative.hasVideo()
            keyframesMs = Mp4SplitNative.getKeyframesMs()
            splitPointsMs.clear()
            excludedKeys.clear()
            rangeStartMs = 0.0
            rangeEndMs = durationMs

            fileNameText.text = displayName
            metaSummaryText.text = "${openRes.second} • ${formatBytes(file.length())}"
            durTimeText.text = formatTime(durationMs)
            curTimeText.text = formatTime(0.0)
            seekBar.max = max(1, durationMs.roundToLong().toInt())
            seekBar.progress = 0

            audioOnlyLabel.visibility = if (hasVideo) View.GONE else View.VISIBLE
            videoView.setVideoPath(file.absolutePath)

            previewCard.visibility = View.VISIBLE
            controlsCard.visibility = View.VISIBLE
            resultsCard.visibility = View.GONE
            resultsListContainer.removeAllViews()
            hideBanner()
            updateTypedPreview()
            updateSplitUi()
        }
    }

    private fun getCurrentMs(): Double =
        videoView.currentPosition.coerceIn(0, max(0, durationMs.toInt())).toDouble()

    private fun seekToMs(ms: Double, snap: Boolean) {
        if (activeFile == null) return
        var target = ms.coerceIn(0.0, durationMs)
        if (snap && hasVideo) {
            val snapped = Mp4SplitNative.findKeyframeMs(target, Mp4SplitNative.SNAP_NEAREST)
            if (snapped >= 0.0) target = snapped
        }
        videoView.seekTo(target.roundToLong().toInt())
        seekBar.progress = target.roundToLong().toInt()
        curTimeText.text = formatTime(target)
    }

    private fun jumpKeyframe(dir: Int) {
        if (keyframesMs.isEmpty()) return
        val cur = getCurrentMs()
        var target = cur
        if (dir < 0) {
            for (i in keyframesMs.indices.reversed()) {
                if (keyframesMs[i] < cur - 15.0) {
                    target = keyframesMs[i]
                    break
                }
            }
        } else {
            for (kf in keyframesMs) {
                if (kf > cur + 15.0) {
                    target = kf
                    break
                }
            }
        }
        seekToMs(target, false)
    }

    private fun togglePlayPause() {
        if (activeFile == null) return
        if (videoView.isPlaying) {
            videoView.pause()
            playPauseBtn.text = "Play"
            handler.removeCallbacks(uiTicker)
        } else {
            videoView.start()
            playPauseBtn.text = "Pause"
            handler.post(uiTicker)
        }
    }

    private fun updateTypedPreview() {
        val raw = typeSplitInput.text.toString()
        val parsed = SmartTimeParser.parse(raw, durationMs)
        typedAltBtn.visibility = View.GONE
        when {
            raw.isBlank() -> {
                typedSplitPreview.text = "Smart time: 1:23.5, 90, 1m30s, 130 → 1:30"
                typedSplitPreview.setTextColor(ContextCompat.getColor(this, R.color.text_muted))
            }
            parsed.ms != null -> {
                val snapNote = if (kfSnapSwitch.isChecked && hasVideo) {
                    val kf = Mp4SplitNative.findKeyframeMs(parsed.ms, Mp4SplitNative.SNAP_NEAREST)
                    if (abs(kf - parsed.ms) > 10.0) " (snaps to ${formatTime(kf)})" else ""
                } else {
                    ""
                }
                typedSplitPreview.text = "Will add: ${formatTime(parsed.ms)}$snapNote"
                typedSplitPreview.setTextColor(ContextCompat.getColor(this, R.color.accent))
                if (parsed.altMs != null && parsed.altLabel != null) {
                    typedAltBtn.text = "Use ${formatTime(parsed.altMs)} (${parsed.altLabel})"
                    typedAltBtn.visibility = View.VISIBLE
                    typedAltBtn.setOnClickListener {
                        addSplitPointAt(parsed.altMs)
                        typeSplitInput.setText("")
                        seekToMs(parsed.altMs, kfSnapSwitch.isChecked)
                    }
                }
            }
            else -> {
                typedSplitPreview.text = parsed.error ?: "Invalid time"
                typedSplitPreview.setTextColor(ContextCompat.getColor(this, R.color.danger))
            }
        }
    }

    private fun submitTypedSplitPoint() {
        if (activeFile == null) return
        val parsed = SmartTimeParser.parse(typeSplitInput.text.toString(), durationMs)
        if (parsed.ms == null) {
            showBanner(parsed.error ?: "Enter a valid split time.", BannerType.WARN)
            return
        }
        val target = parsed.ms
        addSplitPointAt(target)
        typeSplitInput.setText("")
        seekToMs(target, kfSnapSwitch.isChecked)
    }

    private fun addSplitPointAt(rawMs: Double) {
        if (activeFile == null) return
        var p = rawMs.coerceIn(0.0, durationMs)
        if (kfSnapSwitch.isChecked && hasVideo) {
            val snapped = Mp4SplitNative.findKeyframeMs(p, Mp4SplitNative.SNAP_NEAREST)
            if (snapped >= 0.0) p = snapped
        }
        if (p <= 50.0 || p >= durationMs - 50.0) {
            showBanner("Move away from the very start or end to add a split point.", BannerType.WARN)
            return
        }
        if (splitPointsMs.any { abs(it - p) < 50.0 }) {
            showBanner("A split point already exists at ${formatTime(p)}.", BannerType.WARN)
            return
        }
        splitPointsMs.add(p)
        splitPointsMs.sort()
        hideBanner()
        updateSplitUi()
    }

    private fun renderQuickChips() {
        quickChipsRow.removeAllViews()
        val items = if (rbByCount.isChecked) {
            listOf("2" to "2", "3" to "3", "4" to "4", "5" to "5", "10" to "10")
        } else {
            listOf("15s" to "15", "30s" to "30", "1m" to "60", "3m" to "180", "5m" to "300")
        }
        for ((label, value) in items) {
            val btn = MaterialButton(
                this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle
            ).apply {
                text = label
                isAllCaps = false
                setTextColor(ContextCompat.getColor(context, R.color.text_primary))
                strokeColor = android.content.res.ColorStateList.valueOf(
                    ContextCompat.getColor(context, R.color.border)
                )
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, dp(36)
                ).apply { marginEnd = dp(6) }
                insetTop = 0
                insetBottom = 0
                setOnClickListener {
                    equalValueInput.setText(value)
                    generateEqualParts()
                }
            }
            quickChipsRow.addView(btn)
        }
    }

    private fun generateEqualParts() {
        if (activeFile == null) return
        val targets = mutableListOf<Double>()
        if (rbByCount.isChecked) {
            val n = (equalValueInput.text.toString().toIntOrNull() ?: 2).coerceIn(2, 100)
            for (i in 1 until n) {
                targets.add((durationMs * i) / n)
            }
        } else {
            val sec = (equalValueInput.text.toString().toDoubleOrNull() ?: 30.0).coerceAtLeast(1.0)
            val stepMs = sec * 1000.0
            var t = stepMs
            while (t < durationMs - 250.0) {
                targets.add(t)
                t += stepMs
            }
        }
        val pts = mutableListOf<Double>()
        for (t in targets) {
            val snapped = if (kfSnapSwitch.isChecked && hasVideo) {
                Mp4SplitNative.findKeyframeMs(t, Mp4SplitNative.SNAP_NEAREST)
            } else {
                t
            }
            if (snapped > 50.0 && snapped < durationMs - 50.0 && pts.none { abs(it - snapped) < 50.0 }) {
                pts.add(snapped)
            }
        }
        pts.sort()
        if (pts.isEmpty()) {
            showBanner("Video is too short for those settings.", BannerType.WARN)
            return
        }
        splitPointsMs.clear()
        splitPointsMs.addAll(pts)
        excludedKeys.clear()
        val label = if (kfSnapSwitch.isChecked) "keyframe-aligned" else "exact (no re-encode)"
        showBanner("Generated ${pts.size + 1} $label parts.", BannerType.OK)
        updateSplitUi()
    }

    private fun buildPointSegments(): List<SegmentSpec> {
        if (activeFile == null || splitPointsMs.isEmpty()) return emptyList()
        val bounds = listOf(0.0) + splitPointsMs + listOf(durationMs)
        val out = mutableListOf<SegmentSpec>()
        val useKf = kfSnapSwitch.isChecked
        for (i in 0 until bounds.size - 1) {
            val reqS = bounds[i]
            val reqE = bounds[i + 1]
            if (reqE - reqS < 10.0) continue
            val snapStart = if (useKf) {
                if (i == 0) Mp4SplitNative.SNAP_FLOOR else Mp4SplitNative.SNAP_NEAREST
            } else {
                Mp4SplitNative.SNAP_EXACT
            }
            val snapEnd = useKf && i < bounds.size - 2
            val res = Mp4SplitNative.resolveRange(reqS, reqE, snapStart, snapEnd) ?: continue
            if (res.second - res.first < 10.0) continue
            val key = "${res.first.roundToLong()}-${res.second.roundToLong()}"
            out.add(
                SegmentSpec(
                    reqStartMs = reqS,
                    reqEndMs = reqE,
                    startMs = res.first,
                    endMs = res.second,
                    startSnapMode = snapStart,
                    snapEndKf = snapEnd,
                    checked = !excludedKeys.contains(key),
                    key = key,
                    pointIndexAfter = if (i < bounds.size - 2) i else -1
                )
            )
        }
        return out
    }

    private fun updateSplitUi() {
        if (activeFile == null) return
        val isRange = splitMode == 1
        segmentSection.visibility = if (isRange) View.GONE else View.VISIBLE

        if (isRange) {
            rangeStartText.text = "Start: ${formatTime(rangeStartMs)}"
            rangeEndText.text = "End: ${formatTime(rangeEndMs)}"
            if (rangeEndMs <= rangeStartMs) {
                rangeResolvedText.text = "End time must be after start time."
                splitExportBtn.isEnabled = false
                splitExportBtn.text = "Invalid Time Range"
            } else {
                val startMode = if (kfSnapSwitch.isChecked) Mp4SplitNative.SNAP_FLOOR else Mp4SplitNative.SNAP_EXACT
                val res = Mp4SplitNative.resolveRange(
                    rangeStartMs, rangeEndMs, startMode, snapEndCheck.isChecked
                )
                if (res == null) {
                    rangeResolvedText.text = Mp4SplitNative.getLastError()
                    splitExportBtn.isEnabled = false
                    splitExportBtn.text = "Invalid Time Range"
                } else {
                    val dur = res.second - res.first
                    val modeNote = if (kfSnapSwitch.isChecked) "keyframe start" else "exact edit-list cut, no re-encode"
                    rangeResolvedText.text =
                        "Lossless cut ($modeNote): ${formatTime(res.first)} → ${formatTime(res.second)} (${formatTime(dur)})"
                    splitExportBtn.isEnabled = true
                    splitExportBtn.text = "Export Lossless Clip"
                }
            }
            return
        }

        val segs = buildPointSegments()
        renderSegmentList(segs)
        val selected = segs.count { it.checked }
        splitExportBtn.isEnabled = selected > 0
        splitExportBtn.text = if (selected > 0) {
            "Start Splitting ($selected ${if (selected == 1) "clip" else "clips"})"
        } else {
            "Add Split Points First"
        }
    }

    private fun renderSegmentList(segs: List<SegmentSpec>) {
        segmentListContainer.removeAllViews()
        if (segs.isEmpty()) {
            segmentSummaryText.text = "No split points yet"
            return
        }
        val selected = segs.count { it.checked }
        val modeNote = if (kfSnapSwitch.isChecked) "keyframe-aligned" else "exact edit-list, no re-encode"
        segmentSummaryText.text = "$selected of ${segs.size} selected ($modeNote)"
        val fileBytes = activeFile?.length() ?: 0L

        segs.forEachIndexed { idx, seg ->
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setBackgroundResource(R.drawable.bg_item)
                setPadding(dp(8), dp(8), dp(8), dp(8))
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { bottomMargin = dp(6) }
            }

            val cb = CheckBox(this).apply {
                isChecked = seg.checked
                setOnCheckedChangeListener { _, isChecked ->
                    if (isChecked) excludedKeys.remove(seg.key) else excludedKeys.add(seg.key)
                    updateSplitUi()
                }
            }

            val dur = seg.endMs - seg.startMs
            val estBytes = if (durationMs > 0.0) ((fileBytes * dur) / durationMs).toLong() else 0L
            val label = TextView(this).apply {
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                setPadding(dp(4), 0, dp(4), 0)
                text = String.format(
                    Locale.US, "#%02d  %s → %s\n%s • ~%s",
                    idx + 1, formatTime(seg.startMs), formatTime(seg.endMs),
                    formatTime(dur), formatBytes(estBytes)
                )
                setTextColor(ContextCompat.getColor(context, R.color.text_primary))
                textSize = 12.5f
                setOnClickListener { seekToMs(seg.startMs, false) }
            }

            row.addView(cb)
            row.addView(label)

            if (seg.pointIndexAfter >= 0) {
                val rmBtn = MaterialButton(
                    this, null, com.google.android.material.R.attr.borderlessButtonStyle
                ).apply {
                    text = "×"
                    textSize = 18f
                    setTextColor(ContextCompat.getColor(context, R.color.danger))
                    layoutParams = LinearLayout.LayoutParams(dp(40), dp(40))
                    setPadding(0, 0, 0, 0)
                    setOnClickListener {
                        splitPointsMs.removeAt(seg.pointIndexAfter)
                        updateSplitUi()
                    }
                }
                row.addView(rmBtn)
            }
            segmentListContainer.addView(row)
        }
    }

    private fun runSplitAndExport() {
        val src = activeFile ?: return
        val baseName = activeDisplayName.substringBeforeLast('.').ifBlank { "video" }
            .replace(Regex("""[\\/:*?"<>|]"""), "_")
        val ext = activeDisplayName.substringAfterLast('.', "mp4").lowercase(Locale.US)
            .let { if (it in setOf("mp4", "m4a", "m4v", "mov")) it else "mp4" }
        val mime = if (!hasVideo || ext == "m4a") "audio/mp4" else "video/mp4"

        val jobs = if (splitMode == 1) {
            listOf(
                Triple(
                    "${baseName}_clip.$ext",
                    SegmentSpec(
                        rangeStartMs, rangeEndMs, rangeStartMs, rangeEndMs,
                        if (kfSnapSwitch.isChecked) Mp4SplitNative.SNAP_FLOOR else Mp4SplitNative.SNAP_EXACT,
                        snapEndCheck.isChecked, true, "range", -1
                    ),
                    0
                )
            )
        } else {
            buildPointSegments().filter { it.checked }.mapIndexed { i, seg ->
                Triple(String.format(Locale.US, "%s%02d.%s", baseName, i + 1, ext), seg, i)
            }
        }
        if (jobs.isEmpty()) return

        splitExportBtn.isEnabled = false
        splitProgressBar.visibility = View.VISIBLE
        splitProgressBar.progress = 0
        resultsCard.visibility = View.GONE
        resultsListContainer.removeAllViews()

        val t0 = System.currentTimeMillis()
        lifecycleScope.launch {
            val exported = mutableListOf<ExportedClip>()
            var errorMsg: String? = null

            withContext(Dispatchers.IO) {
                val outDir = File(cacheDir, "split_out").apply {
                    deleteRecursively()
                    mkdirs()
                }
                for ((idx, triple) in jobs.withIndex()) {
                    val (name, seg, _) = triple
                    val tmpOut = File(outDir, name)
                    val res = Mp4SplitNative.splitToFile(
                        src.absolutePath, tmpOut.absolutePath,
                        seg.reqStartMs, seg.reqEndMs, seg.startSnapMode, seg.snapEndKf
                    )
                    if (res == null) {
                        errorMsg = Mp4SplitNative.getLastError()
                        break
                    }
                    val (uri, savedLoc) = saveClipToDevice(tmpOut, name, mime)
                    tmpOut.delete()
                    exported.add(
                        ExportedClip(name, uri, mime, res.actualStartMs, res.actualEndMs, res.outputSizeBytes, savedLoc)
                    )
                    val pct = (((idx + 1).toFloat() / jobs.size) * 100).toInt()
                    runOnUiThread { splitProgressBar.progress = pct }
                }
            }

            splitProgressBar.visibility = View.GONE
            updateSplitUi()

            if (errorMsg != null) {
                showBanner("Split failed: $errorMsg", BannerType.ERROR)
            } else {
                val elapsed = System.currentTimeMillis() - t0
                renderResults(exported, elapsed)
                showBanner("Exported ${exported.size} lossless clip(s) in ${elapsed} ms.", BannerType.OK)
            }
        }
    }

    private fun saveClipToDevice(tmpFile: File, displayName: String, mime: String): Pair<Uri?, String> {
        val isAudio = mime.startsWith("audio/")
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val relDir = if (isAudio) {
                "${Environment.DIRECTORY_MUSIC}/MP4Splitter"
            } else {
                "${Environment.DIRECTORY_MOVIES}/MP4Splitter"
            }
            val collection = if (isAudio) {
                MediaStore.Audio.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
            } else {
                MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
            }
            val values = ContentValues().apply {
                put(MediaStore.MediaColumns.DISPLAY_NAME, displayName)
                put(MediaStore.MediaColumns.MIME_TYPE, mime)
                put(MediaStore.MediaColumns.RELATIVE_PATH, relDir)
                put(MediaStore.MediaColumns.IS_PENDING, 1)
            }
            val uri = contentResolver.insert(collection, values)
            if (uri != null) {
                contentResolver.openOutputStream(uri)?.use { out ->
                    FileInputStream(tmpFile).use { input -> input.copyTo(out, 65536) }
                }
                values.clear()
                values.put(MediaStore.MediaColumns.IS_PENDING, 0)
                contentResolver.update(uri, values, null, null)
                return Pair(uri, relDir)
            }
        }
        val appDir = File(
            getExternalFilesDir(if (isAudio) Environment.DIRECTORY_MUSIC else Environment.DIRECTORY_MOVIES),
            "MP4Splitter"
        ).apply { mkdirs() }
        val dst = File(appDir, displayName)
        tmpFile.copyTo(dst, overwrite = true)
        return Pair(Uri.fromFile(dst), dst.parent ?: appDir.absolutePath)
    }

    private fun renderResults(clips: List<ExportedClip>, elapsedMs: Long) {
        exportedClips.clear()
        exportedClips.addAll(clips)
        resultsCard.visibility = View.VISIBLE
        saveAllFolderBtn.visibility = if (clips.size >= 2) View.VISIBLE else View.GONE
        val loc = clips.firstOrNull()?.savedLocation ?: "MP4Splitter"
        resultsSummaryText.text =
            "Created ${clips.size} lossless ${if (clips.size == 1) "clip" else "clips"} in ${elapsedMs} ms • Saved to $loc"
        resultsListContainer.removeAllViews()

        for (clip in clips) {
            renderClipCard(clip, isFullDownload = false)
        }
    }

    private fun renderClipCard(clip: ExportedClip, isFullDownload: Boolean) {
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundResource(R.drawable.bg_item)
            setPadding(dp(12), dp(12), dp(12), dp(12))
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { bottomMargin = dp(8) }
        }

        val title = TextView(this).apply {
            text = clip.name
            setTextColor(ContextCompat.getColor(context, R.color.text_primary))
            textSize = 13.5f
            setTypeface(null, android.graphics.Typeface.BOLD)
        }
        val meta = TextView(this).apply {
            text = if (isFullDownload) {
                "MP3 Audio • ${formatBytes(clip.sizeBytes)} • ${clip.savedLocation}"
            } else {
                val dur = clip.endMs - clip.startMs
                "${formatTime(clip.startMs)} → ${formatTime(clip.endMs)} (${formatTime(dur)}) • ${formatBytes(clip.sizeBytes)}"
            }
            setTextColor(ContextCompat.getColor(context, R.color.text_muted))
            textSize = 12f
            setPadding(0, dp(2), 0, dp(6))
        }

        val btns = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val playBtn = MaterialButton(
            this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle
        ).apply {
            text = "Play"
            isAllCaps = false
            setTextColor(ContextCompat.getColor(context, R.color.text_primary))
            strokeColor = android.content.res.ColorStateList.valueOf(
                ContextCompat.getColor(context, R.color.border)
            )
            layoutParams = LinearLayout.LayoutParams(0, dp(38), 1f).apply { marginEnd = dp(6) }
            insetTop = 0; insetBottom = 0
            isEnabled = clip.uri != null && clip.uri!!.scheme == "content"
            setOnClickListener {
                val viewIntent = Intent(Intent.ACTION_VIEW).apply {
                    setDataAndType(clip.uri, clip.mimeType)
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                }
                runCatching { startActivity(viewIntent) }
            }
        }
        val renameBtn = MaterialButton(
            this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle
        ).apply {
            text = "Rename"
            isAllCaps = false
            setTextColor(ContextCompat.getColor(context, R.color.text_primary))
            strokeColor = android.content.res.ColorStateList.valueOf(
                ContextCompat.getColor(context, R.color.border)
            )
            layoutParams = LinearLayout.LayoutParams(0, dp(38), 1f).apply { marginEnd = dp(6) }
            insetTop = 0; insetBottom = 0
            isEnabled = clip.uri != null
            setOnClickListener { showRenameDialog(clip, title) }
        }
        val shareBtn = MaterialButton(this).apply {
            text = "Share"
            isAllCaps = false
            setTextColor(Color.WHITE)
            backgroundTintList = android.content.res.ColorStateList.valueOf(
                ContextCompat.getColor(context, R.color.primary)
            )
            layoutParams = LinearLayout.LayoutParams(0, dp(38), 1f)
            insetTop = 0; insetBottom = 0
            isEnabled = clip.uri != null && clip.uri!!.scheme == "content"
            setOnClickListener {
                val shareTitle = clip.name.substringBeforeLast('.')
                val shareIntent = Intent(Intent.ACTION_SEND).apply {
                    type = clip.mimeType
                    putExtra(Intent.EXTRA_STREAM, clip.uri)
                    putExtra(Intent.EXTRA_SUBJECT, shareTitle)
                    putExtra(Intent.EXTRA_TITLE, shareTitle)
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                }
                runCatching { startActivity(Intent.createChooser(shareIntent, "Share file")) }
            }
        }
        btns.addView(playBtn)
        btns.addView(renameBtn)
        btns.addView(shareBtn)
        box.addView(title)
        box.addView(meta)
        box.addView(btns)

        val saveBtn = MaterialButton(this).apply {
            text = "Download to Folder"
            isAllCaps = false
            setTextColor(ContextCompat.getColor(context, R.color.accent_dark))
            backgroundTintList = android.content.res.ColorStateList.valueOf(
                ContextCompat.getColor(context, R.color.accent)
            )
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(40)
            ).apply { topMargin = dp(6) }
            insetTop = 0; insetBottom = 0
            cornerRadius = dp(10)
            isEnabled = clip.uri != null
            setOnClickListener {
                pendingSaveClip = clip
                if (clip.mimeType.startsWith("audio/")) {
                    saveAudioDoc.launch(clip.name)
                } else {
                    saveVideoDoc.launch(clip.name)
                }
            }
        }
        box.addView(saveBtn)

        if (clip.mimeType.startsWith("video/") && clip.uri != null && clip.uri!!.scheme == "content") {
            val ytBtn = MaterialButton(this).apply {
                text = "Upload to YouTube"
                isAllCaps = false
                setTextColor(Color.WHITE)
                backgroundTintList = android.content.res.ColorStateList.valueOf(
                    Color.parseColor("#CC0000")
                )
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, dp(40)
                ).apply { topMargin = dp(6) }
                insetTop = 0; insetBottom = 0
                cornerRadius = dp(10)
                setOnClickListener { launchYouTubeUpload(clip) }
            }
            box.addView(ytBtn)
        }

        resultsListContainer.addView(box)
    }

    private fun showRenameDialog(clip: ExportedClip, titleView: TextView) {
        val ext = clip.name.substringAfterLast('.', "")
        val currentBase = if (ext.isNotEmpty()) clip.name.substringBeforeLast('.') else clip.name
        val input = EditText(this).apply {
            setText(currentBase)
            setSelection(currentBase.length)
            setSingleLine(true)
            hint = "New name"
            setPadding(dp(16), dp(12), dp(16), dp(12))
        }
        AlertDialog.Builder(this)
            .setTitle(if (ext.isNotEmpty()) "Rename (keeps .$ext)" else "Rename file")
            .setView(input)
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Rename") { _, _ ->
                val raw = input.text.toString().trim()
                    .replace(Regex("""[\\/:*?"<>|]"""), "_")
                if (raw.isEmpty()) {
                    showBanner("Filename cannot be empty.", BannerType.WARN)
                    return@setPositiveButton
                }
                val newName = if (ext.isNotEmpty() && !raw.endsWith(".$ext", ignoreCase = true)) {
                    "$raw.$ext"
                } else {
                    raw
                }
                if (newName == clip.name) return@setPositiveButton
                renameExportedClip(clip, newName, titleView)
            }
            .show()
    }

    private fun renameExportedClip(clip: ExportedClip, newName: String, titleView: TextView) {
        val uri = clip.uri ?: return
        lifecycleScope.launch {
            val res = withContext(Dispatchers.IO) {
                try {
                    if (uri.scheme == "content") {
                        val values = ContentValues().apply {
                            put(MediaStore.MediaColumns.DISPLAY_NAME, newName)
                        }
                        val updated = contentResolver.update(uri, values, null, null)
                        if (updated <= 0) {
                            return@withContext Result.failure<Pair<Uri, String>>(
                                IllegalStateException("System could not rename the file.")
                            )
                        }
                        val actualName = queryDisplayName(uri) ?: newName
                        Result.success(Pair(uri, actualName))
                    } else {
                        val oldFile = File(uri.path ?: return@withContext Result.failure(
                            IllegalStateException("Invalid file path.")
                        ))
                        val newFile = File(oldFile.parentFile, newName)
                        if (newFile.exists()) {
                            return@withContext Result.failure(
                                IllegalStateException("A file named $newName already exists.")
                            )
                        }
                        if (!oldFile.renameTo(newFile)) {
                            return@withContext Result.failure(
                                IllegalStateException("Could not rename file on storage.")
                            )
                        }
                        Result.success(Pair(Uri.fromFile(newFile), newFile.name))
                    }
                } catch (t: Throwable) {
                    Result.failure(t)
                }
            }
            res.onSuccess { (newUri, actualName) ->
                clip.uri = newUri
                clip.name = actualName
                titleView.text = actualName
                showBanner("Renamed to $actualName", BannerType.OK)
            }.onFailure { err ->
                showBanner("Rename failed: ${err.message}", BannerType.ERROR)
            }
        }
    }

    private fun copyClipToTargetUri(clip: ExportedClip, targetUri: Uri) {
        val srcUri = clip.uri ?: return
        lifecycleScope.launch {
            val res = withContext(Dispatchers.IO) {
                try {
                    val input = if (srcUri.scheme == "content") {
                        contentResolver.openInputStream(srcUri)
                    } else {
                        FileInputStream(File(srcUri.path ?: ""))
                    } ?: return@withContext Result.failure<Unit>(
                        IllegalStateException("Could not open source clip.")
                    )
                    input.use { src ->
                        val out = contentResolver.openOutputStream(targetUri)
                            ?: return@withContext Result.failure<Unit>(
                                IllegalStateException("Could not open destination file.")
                            )
                        out.use { dst -> src.copyTo(dst, 65536) }
                    }
                    Result.success(Unit)
                } catch (t: Throwable) {
                    Result.failure(t)
                }
            }
            res.onSuccess {
                showBanner("Saved ${clip.name} to selected folder!", BannerType.OK)
            }.onFailure { err ->
                showBanner("Save failed: ${err.message}", BannerType.ERROR)
            }
        }
    }

    private fun saveAllClipsToFolder(treeUri: Uri) {
        val clips = exportedClips.toList()
        if (clips.isEmpty()) return
        saveAllFolderBtn.isEnabled = false
        showBanner("Saving ${clips.size} clip(s) to selected folder...", BannerType.WARN)
        lifecycleScope.launch {
            var savedCount = 0
            var failMsg: String? = null
            withContext(Dispatchers.IO) {
                try {
                    val treeDocId = DocumentsContract.getTreeDocumentId(treeUri)
                    val parentDocUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, treeDocId)
                    for (clip in clips) {
                        val srcUri = clip.uri ?: continue
                        val createdUri = DocumentsContract.createDocument(
                            contentResolver, parentDocUri, clip.mimeType, clip.name
                        ) ?: continue
                        val input = if (srcUri.scheme == "content") {
                            contentResolver.openInputStream(srcUri)
                        } else {
                            FileInputStream(File(srcUri.path ?: ""))
                        } ?: continue
                        input.use { src ->
                            contentResolver.openOutputStream(createdUri)?.use { dst ->
                                src.copyTo(dst, 65536)
                            }
                        }
                        savedCount++
                    }
                } catch (t: Throwable) {
                    failMsg = t.message ?: t::class.java.simpleName
                }
            }
            saveAllFolderBtn.isEnabled = true
            if (failMsg != null) {
                showBanner("Saved $savedCount/${clips.size}; error: $failMsg", BannerType.ERROR)
            } else {
                showBanner("Saved $savedCount clip(s) to selected folder!", BannerType.OK)
            }
        }
    }

    private fun launchYouTubeUpload(clip: ExportedClip) {
        val uri = clip.uri ?: return
        val videoTitle = clip.name.substringBeforeLast('.')
        val ytIntent = Intent(Intent.ACTION_SEND).apply {
            type = clip.mimeType
            putExtra(Intent.EXTRA_STREAM, uri)
            putExtra(Intent.EXTRA_TITLE, videoTitle)
            putExtra(Intent.EXTRA_SUBJECT, videoTitle)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            setPackage("com.google.android.youtube")
        }
        try {
            if (ytIntent.resolveActivity(packageManager) != null) {
                startActivity(ytIntent)
                return
            }
        } catch (_: Throwable) {
            // Fall through to chooser
        }
        val chooser = Intent(Intent.ACTION_SEND).apply {
            type = clip.mimeType
            putExtra(Intent.EXTRA_STREAM, uri)
            putExtra(Intent.EXTRA_TITLE, videoTitle)
            putExtra(Intent.EXTRA_SUBJECT, videoTitle)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        runCatching {
            startActivity(Intent.createChooser(chooser, "Select YouTube to upload"))
        }.onFailure { err ->
            showBanner("Could not open YouTube upload: ${err.message}", BannerType.ERROR)
        }
    }

    private enum class BannerType { OK, WARN, ERROR }

    private fun showBanner(msg: String, type: BannerType) {
        statusBanner.text = msg
        val bg = when (type) {
            BannerType.OK -> Color.parseColor("#163826")
            BannerType.WARN -> Color.parseColor("#382E12")
            BannerType.ERROR -> Color.parseColor("#3C1818")
        }
        val stroke = when (type) {
            BannerType.OK -> Color.parseColor("#22C55E")
            BannerType.WARN -> Color.parseColor("#FBBF24")
            BannerType.ERROR -> Color.parseColor("#F87171")
        }
        statusBanner.background = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = dp(10).toFloat()
            setColor(bg)
            setStroke(dp(1), stroke)
        }
        statusBanner.visibility = View.VISIBLE
    }

    private fun hideBanner() {
        statusBanner.visibility = View.GONE
    }

    private fun formatTime(ms: Double): String {
        val safe = max(0L, ms.roundToLong())
        val totalSec = safe / 1000
        val remMs = safe % 1000
        val h = totalSec / 3600
        val m = (totalSec % 3600) / 60
        val s = totalSec % 60
        return if (h > 0) {
            String.format(Locale.US, "%d:%02d:%02d.%03d", h, m, s, remMs)
        } else {
            String.format(Locale.US, "%d:%02d.%03d", m, s, remMs)
        }
    }

    private fun formatBytes(bytes: Long): String {
        if (bytes <= 0) return "0 B"
        val b = bytes.toDouble()
        return when {
            b < 1024 -> "$bytes B"
            b < 1048576 -> String.format(Locale.US, "%.1f KB", b / 1024)
            b < 1073741824 -> String.format(Locale.US, "%.2f MB", b / 1048576)
            else -> String.format(Locale.US, "%.2f GB", b / 1073741824)
        }
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()
}
