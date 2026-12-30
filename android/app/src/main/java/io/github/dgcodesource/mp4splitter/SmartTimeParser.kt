package io.github.dgcodesource.mp4splitter

import kotlin.math.roundToLong

object SmartTimeParser {

    data class ParseResult(
        val ms: Double?,
        val altMs: Double? = null,
        val altLabel: String? = null,
        val error: String? = null
    )

    private val unitPattern = Regex("""(\d+(?:[.,]\d+)?)\s*(hours?|hrs?|h|minutes?|mins?|m|seconds?|secs?|s)""", RegexOption.IGNORE_CASE)
    private val clockPattern = Regex("""^\d+(?:[:\s]+\d+){1,2}(?:\.\d+)?$""")
    private val digitsOnlyPattern = Regex("""^\d+$""")
    private val decimalPattern = Regex("""^\d+\.\d+$""")

    fun parse(raw: String, durationMs: Double): ParseResult {
        var s = raw.trim().replace(',', '.')
        if (s.isEmpty()) return ParseResult(ms = null)

        // Interpret trailing colon naturally while typing: "1:" -> "1:00", "1:23:" -> "1:23:00"
        if (s.endsWith(":")) {
            val trimmed = s.trimEnd(':')
            if (trimmed.isNotEmpty() && trimmed.all { it.isDigit() || it == ':' }) {
                val colonCount = trimmed.count { it == ':' }
                if (colonCount <= 1) s = "$trimmed:00"
                else s = trimmed
            } else {
                s = trimmed
            }
        }
        while (s.endsWith(".")) {
            s = s.dropLast(1).trim()
        }
        if (s.isEmpty()) return ParseResult(ms = null)

        // 1. Unit shorthand: e.g. "1h5m10s", "2m30s", "90s", "1.5m"
        val unitMatches = unitPattern.findAll(s).toList()
        if (unitMatches.isNotEmpty() &&
            unitMatches.joinToString("") { it.value }.replace(" ", "").equals(s.replace(" ", ""), ignoreCase = true)
        ) {
            var totalSec = 0.0
            for (m in unitMatches) {
                val v = m.groupValues[1].toDoubleOrNull() ?: return ParseResult(null, error = "Invalid number")
                val u = m.groupValues[2].lowercase()
                totalSec += when {
                    u.startsWith("h") -> v * 3600.0
                    u.startsWith("m") -> v * 60.0
                    else -> v
                }
            }
            return validate(totalSec * 1000.0, durationMs)
        }

        // 2. Colon or space separated: "1:23", "1:23.450", "01:02:03", "1 23"
        if (clockPattern.matches(s)) {
            val parts = s.split(Regex("""[:\s]+"""))
            var sec = 0.0
            for ((idx, p) in parts.withIndex()) {
                val v = p.toDoubleOrNull() ?: return ParseResult(null, error = "Invalid time")
                if (idx > 0 && v >= 60.0) {
                    return ParseResult(null, error = "Minutes/seconds must be < 60")
                }
                sec = sec * 60.0 + v
            }
            return validate(sec * 1000.0, durationMs)
        }

        // 3. Explicit decimal seconds: "12.5", "90.25"
        if (decimalPattern.matches(s)) {
            val sec = s.toDoubleOrNull() ?: return ParseResult(null, error = "Invalid seconds")
            return validate(sec * 1000.0, durationMs)
        }

        // 4. Digits-only intelligent numpad typing (no colons required!)
        if (digitsOnlyPattern.matches(s)) {
            val plainSec = s.toLongOrNull() ?: return ParseResult(null, error = "Number too large")
            val plainMs = plainSec * 1000.0

            // 1-2 digits -> plain seconds
            if (s.length <= 2) {
                return validate(plainMs, durationMs)
            }

            // 3-4 digits -> M:SS / MM:SS when last 2 digits < 60, else plain seconds
            if (s.length in 3..4) {
                val ss = s.takeLast(2).toLong()
                val mm = s.dropLast(2).toLong()
                val clockMs = if (ss < 60) (mm * 60 + ss) * 1000.0 else null
                val clockValid = clockMs != null && isValidInterior(clockMs, durationMs)
                val plainValid = isValidInterior(plainMs, durationMs)

                return when {
                    clockValid && plainValid && clockMs != plainMs ->
                        ParseResult(
                            ms = clockMs,
                            altMs = plainMs,
                            altLabel = "${plainSec}s"
                        )
                    clockValid -> ParseResult(ms = clockMs)
                    plainValid -> ParseResult(ms = plainMs)
                    clockMs != null -> validate(clockMs, durationMs)
                    else -> validate(plainMs, durationMs)
                }
            }

            // 5-6 digits -> H:MM:SS when MM < 60 && SS < 60
            if (s.length in 5..6) {
                val ss = s.takeLast(2).toLong()
                val mm = s.dropLast(2).takeLast(2).toLong()
                val hh = s.dropLast(4).toLong()
                if (mm < 60 && ss < 60) {
                    val hmsMs = ((hh * 3600) + (mm * 60) + ss) * 1000.0
                    if (isValidInterior(hmsMs, durationMs)) return ParseResult(ms = hmsMs)
                    return validate(hmsMs, durationMs)
                }
                return validate(plainMs, durationMs)
            }

            return validate(plainMs, durationMs)
        }

        return ParseResult(null, error = "Try 1:23, 1:23.5, 90, 1m30s, or 130")
    }

    private fun isValidInterior(ms: Double, durationMs: Double): Boolean =
        ms > 50.0 && (durationMs <= 0.0 || ms < durationMs - 50.0)

    private fun validate(ms: Double, durationMs: Double): ParseResult {
        if (ms <= 50.0) {
            return ParseResult(null, error = "Time must be after 0:00.050")
        }
        if (durationMs > 0.0 && ms >= durationMs - 50.0) {
            return ParseResult(null, error = "Must be before video end (${formatShort(durationMs)})")
        }
        return ParseResult(ms = ms)
    }

    private fun formatShort(ms: Double): String {
        val totalSec = (ms.roundToLong() / 1000).coerceAtLeast(0)
        val h = totalSec / 3600
        val m = (totalSec % 3600) / 60
        val s = totalSec % 60
        return if (h > 0) "%d:%02d:%02d".format(h, m, s) else "%d:%02d".format(m, s)
    }
}
