package com.clipquicksend.app.ui

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Matrix
import android.graphics.PointF
import android.graphics.RectF
import android.util.AttributeSet
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import androidx.appcompat.widget.AppCompatImageView

/**
 * Lightweight matrix-based ImageView supporting pinch-to-zoom (1x–5x),
 * double-tap zoom toggle (1x <-> 2.5x), and bounded pan with zero external deps.
 */
class ZoomableImageView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null,
    defStyleAttr: Int = 0
) : AppCompatImageView(context, attrs, defStyleAttr) {

    private val drawMatrix = Matrix()
    private val matrixValues = FloatArray(9)
    private var baseScale = 1f
    private var currentScaleFactor = 1f
    private val minFactor = 1f
    private val maxFactor = 5f
    private val lastTouch = PointF()
    private var dragging = false

    private val scaleDetector = ScaleGestureDetector(
        context,
        object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(detector: ScaleGestureDetector): Boolean {
                val desired = (currentScaleFactor * detector.scaleFactor).coerceIn(minFactor, maxFactor)
                val delta = desired / currentScaleFactor
                if (delta != 1f) {
                    currentScaleFactor = desired
                    drawMatrix.postScale(delta, delta, detector.focusX, detector.focusY)
                    clampTranslation()
                    imageMatrix = drawMatrix
                }
                return true
            }
        }
    )

    private val gestureDetector = GestureDetector(
        context,
        object : GestureDetector.SimpleOnGestureListener() {
            override fun onDoubleTap(e: MotionEvent): Boolean {
                val target = if (currentScaleFactor > 1.25f) 1f else 2.5f
                if (target == 1f) {
                    resetToFitCenter()
                } else {
                    val delta = target / currentScaleFactor
                    currentScaleFactor = target
                    drawMatrix.postScale(delta, delta, e.x, e.y)
                    clampTranslation()
                    imageMatrix = drawMatrix
                }
                return true
            }
        }
    )

    init {
        scaleType = ScaleType.MATRIX
    }

    override fun setImageBitmap(bm: Bitmap?) {
        super.setImageBitmap(bm)
        post { resetToFitCenter() }
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        if (w != oldw || h != oldh) {
            resetToFitCenter()
        }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        scaleDetector.onTouchEvent(event)
        gestureDetector.onTouchEvent(event)

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                lastTouch.set(event.x, event.y)
                dragging = currentScaleFactor > 1.01f
                parent?.requestDisallowInterceptTouchEvent(dragging)
            }
            MotionEvent.ACTION_POINTER_DOWN -> {
                dragging = false
                parent?.requestDisallowInterceptTouchEvent(true)
            }
            MotionEvent.ACTION_MOVE -> {
                if (!scaleDetector.isInProgress && dragging && event.pointerCount == 1) {
                    val dx = event.x - lastTouch.x
                    val dy = event.y - lastTouch.y
                    drawMatrix.postTranslate(dx, dy)
                    clampTranslation()
                    imageMatrix = drawMatrix
                    lastTouch.set(event.x, event.y)
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                dragging = false
                parent?.requestDisallowInterceptTouchEvent(false)
            }
            MotionEvent.ACTION_POINTER_UP -> {
                val nextIdx = if (event.actionIndex == 0) 1 else 0
                if (nextIdx < event.pointerCount) {
                    lastTouch.set(event.getX(nextIdx), event.getY(nextIdx))
                    dragging = currentScaleFactor > 1.01f
                }
            }
        }
        return true
    }

    private fun resetToFitCenter() {
        val d = drawable ?: return
        val vw = (width - paddingLeft - paddingRight).toFloat()
        val vh = (height - paddingTop - paddingBottom).toFloat()
        val dw = d.intrinsicWidth.toFloat()
        val dh = d.intrinsicHeight.toFloat()
        if (vw <= 0f || vh <= 0f || dw <= 0f || dh <= 0f) return

        val scale = minOf(vw / dw, vh / dh)
        baseScale = scale
        currentScaleFactor = 1f
        val tx = (vw - dw * scale) * 0.5f + paddingLeft
        val ty = (vh - dh * scale) * 0.5f + paddingTop
        drawMatrix.reset()
        drawMatrix.postScale(scale, scale)
        drawMatrix.postTranslate(tx, ty)
        imageMatrix = drawMatrix
    }

    private fun clampTranslation() {
        val d = drawable ?: return
        val rect = RectF(0f, 0f, d.intrinsicWidth.toFloat(), d.intrinsicHeight.toFloat())
        drawMatrix.mapRect(rect)

        val vw = width.toFloat()
        val vh = height.toFloat()
        val dx = when {
            rect.width() <= vw -> vw * 0.5f - rect.centerX()
            rect.left > 0f -> -rect.left
            rect.right < vw -> vw - rect.right
            else -> 0f
        }
        val dy = when {
            rect.height() <= vh -> vh * 0.5f - rect.centerY()
            rect.top > 0f -> -rect.top
            rect.bottom < vh -> vh - rect.bottom
            else -> 0f
        }
        drawMatrix.postTranslate(dx, dy)
        drawMatrix.getValues(matrixValues)
    }
}
