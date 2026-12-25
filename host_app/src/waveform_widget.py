"""
Interactive Qt 6 QPainter oscilloscope widget for visualizing captured IR waveforms.

Supports:
  - Full-frame overview minimap bar with click/drag viewport navigation
  - Mouse-wheel zoom (1x..60x) anchored around the cursor + horizontal drag pan
  - Color-coded pulse segments (Header / Logic 0 / Logic 1 / Footer / Gap / Stop)
  - Optional simulated 38 kHz carrier burst overlay and GPIO5 active-low RX trace
  - Hover crosshair caliper readout & pulse selection signal
  - Optional red diff highlight bands for comparing two captured frames
"""

from __future__ import annotations

from typing import Dict, Optional, Set

from PySide6.QtCore import QPointF, QRectF, Qt, Signal
from PySide6.QtGui import QColor, QFont, QMouseEvent, QPainter, QPaintEvent, QPen, QWheelEvent
from PySide6.QtWidgets import QSizePolicy, QWidget

from .ir_analyzer import CaptureRecord, PulseAnnotation


class WaveformOscilloscopeWidget(QWidget):
    """High-DPI interactive IR oscilloscope widget."""

    pulse_selected = Signal(object)  # PulseAnnotation or None

    def __init__(self, parent=None) -> None:
        super().__init__(parent)
        self.setMouseTracking(True)
        self.setMinimumHeight(240)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)

        self._record: Optional[CaptureRecord] = None
        self._diff_indices: Set[int] = set()
        self._show_carrier = True
        self._show_rx_inverted = True
        self._dark_theme = True

        # Viewport state (microseconds)
        self._total_us: float = 1.0
        self._view_start_us: float = 0.0
        self._view_span_us: float = 1.0

        # Mouse interaction state
        self._dragging_main = False
        self._dragging_minimap = False
        self._drag_last_x = 0.0
        self._hover_pos: Optional[QPointF] = None
        self._hovered_ann: Optional[PulseAnnotation] = None
        self._selected_pulse_idx: Optional[int] = None

    def set_theme(self, dark: bool) -> None:
        self._dark_theme = dark
        self.update()

    def set_show_carrier(self, enabled: bool) -> None:
        self._show_carrier = enabled
        self.update()

    def set_show_rx_inverted(self, enabled: bool) -> None:
        self._show_rx_inverted = enabled
        self.update()

    def set_diff_indices(self, indices: Set[int]) -> None:
        self._diff_indices = set(indices)
        self.update()

    def set_capture(self, record: Optional[CaptureRecord]) -> None:
        self._record = record
        self._selected_pulse_idx = None
        self._hovered_ann = None
        if record and record.pulses:
            self._total_us = float(max(1000, record.analysis.total_duration_us + 2000))
        else:
            self._total_us = 1.0
        self.reset_zoom()

    def reset_zoom(self) -> None:
        self._view_start_us = 0.0
        self._view_span_us = self._total_us
        self.update()

    def zoom_by(self, factor: float, anchor_ratio: float = 0.5) -> None:
        if not self._record or not self._record.pulses:
            return
        anchor_us = self._view_start_us + self._view_span_us * anchor_ratio
        min_span = max(800.0, self._total_us / 60.0)
        new_span = max(min_span, min(self._total_us, self._view_span_us * factor))
        new_start = anchor_us - new_span * anchor_ratio
        self._view_span_us = new_span
        self._view_start_us = max(0.0, min(self._total_us - new_span, new_start))
        self.update()

    def focus_pulse(self, pulse_index: int) -> None:
        """Zoom and center viewport around a specific pulse index."""
        if not self._record or pulse_index < 0 or pulse_index >= len(self._record.analysis.annotations):
            return
        ann = self._record.analysis.annotations[pulse_index]
        self._selected_pulse_idx = pulse_index
        span = min(self._total_us, max(12000.0, (ann.mark_us + ann.space_us) * 8.0))
        center = ann.start_us + (ann.mark_us + ann.space_us) * 0.5
        self._view_span_us = span
        self._view_start_us = max(0.0, min(self._total_us - span, center - span * 0.5))
        self.update()

    def _palette(self) -> Dict[str, QColor]:
        if self._dark_theme:
            return {
                "bg": QColor("#0d1117"),
                "panel": QColor("#161b22"),
                "border": QColor("#30363d"),
                "grid": QColor("#1f2630"),
                "text": QColor("#e6edf3"),
                "muted": QColor("#8b949e"),
                "header": QColor("#f59e0b"),
                "bit0": QColor("#38bdf8"),
                "bit1": QColor("#22c55e"),
                "footer": QColor("#06b6d4"),
                "gap": QColor("#a78bfa"),
                "stop": QColor("#f97316"),
                "raw": QColor("#60a5fa"),
                "rx": QColor("#34d399"),
                "diff": QColor(248, 81, 73, 55),
                "select": QColor(251, 191, 36, 55),
                "viewport": QColor(56, 139, 253, 55),
                "viewport_border": QColor("#388bfd"),
            }
        return {
            "bg": QColor("#ffffff"),
            "panel": QColor("#f6f8fa"),
            "border": QColor("#d0d7de"),
            "grid": QColor("#eaeef2"),
            "text": QColor("#1f2328"),
            "muted": QColor("#656d76"),
            "header": QColor("#d97706"),
            "bit0": QColor("#0284c7"),
            "bit1": QColor("#16a34a"),
            "footer": QColor("#0891b2"),
            "gap": QColor("#7c3aed"),
            "stop": QColor("#ea580c"),
            "raw": QColor("#2563eb"),
            "rx": QColor("#059669"),
            "diff": QColor(220, 38, 38, 45),
            "select": QColor(217, 119, 6, 45),
            "viewport": QColor(15, 98, 254, 40),
            "viewport_border": QColor("#0f62fe"),
        }

    def _layout_rects(self) -> tuple[QRectF, QRectF]:
        w = float(self.width())
        h = float(self.height())
        mini = QRectF(56.0, 8.0, max(10.0, w - 68.0), 26.0)
        main = QRectF(56.0, 44.0, max(10.0, w - 68.0), max(60.0, h - 72.0))
        return mini, main

    def _us_to_x(self, t_us: float, rect: QRectF) -> float:
        return rect.left() + ((t_us - self._view_start_us) / self._view_span_us) * rect.width()

    def _x_to_us(self, x: float, rect: QRectF) -> float:
        ratio = (x - rect.left()) / max(1.0, rect.width())
        return self._view_start_us + ratio * self._view_span_us

    def _find_ann_at_us(self, t_us: float) -> Optional[PulseAnnotation]:
        if not self._record:
            return None
        for ann in self._record.analysis.annotations:
            end_us = ann.start_us + ann.mark_us + ann.space_us
            if ann.start_us <= t_us <= end_us:
                return ann
        return None

    def wheelEvent(self, event: QWheelEvent) -> None:
        if not self._record or not self._record.pulses:
            return
        _, main = self._layout_rects()
        px = event.position().x()
        ratio = max(0.0, min(1.0, (px - main.left()) / max(1.0, main.width())))
        delta = event.angleDelta().y()
        factor = 0.78 if delta > 0 else 1.28
        self.zoom_by(factor, ratio)
        event.accept()

    def mousePressEvent(self, event: QMouseEvent) -> None:
        if event.button() != Qt.MouseButton.LeftButton or not self._record:
            return
        mini, main = self._layout_rects()
        pos = event.position()
        if mini.contains(pos):
            self._dragging_minimap = True
            self._jump_minimap(pos.x(), mini)
        elif main.contains(pos):
            self._dragging_main = True
            self._drag_last_x = pos.x()
            t_us = self._x_to_us(pos.x(), main)
            ann = self._find_ann_at_us(t_us)
            self._selected_pulse_idx = ann.index if ann else None
            self.pulse_selected.emit(ann)
            self.update()

    def mouseMoveEvent(self, event: QMouseEvent) -> None:
        mini, main = self._layout_rects()
        pos = event.position()
        self._hover_pos = pos

        if self._dragging_minimap and self._record:
            self._jump_minimap(pos.x(), mini)
            return

        if self._dragging_main and self._record:
            dx = pos.x() - self._drag_last_x
            self._drag_last_x = pos.x()
            du = -(dx / max(1.0, main.width())) * self._view_span_us
            self._view_start_us = max(
                0.0, min(self._total_us - self._view_span_us, self._view_start_us + du)
            )
            self.update()
            return

        if self._record and main.contains(pos):
            t_us = self._x_to_us(pos.x(), main)
            self._hovered_ann = self._find_ann_at_us(t_us)
        else:
            self._hovered_ann = None
        self.update()

    def mouseReleaseEvent(self, event: QMouseEvent) -> None:
        if event.button() == Qt.MouseButton.LeftButton:
            self._dragging_main = False
            self._dragging_minimap = False

    def leaveEvent(self, event) -> None:
        self._hover_pos = None
        self._hovered_ann = None
        self.update()
        super().leaveEvent(event)

    def _jump_minimap(self, x: float, mini: QRectF) -> None:
        ratio = max(0.0, min(1.0, (x - mini.left()) / max(1.0, mini.width())))
        center_us = ratio * self._total_us
        self._view_start_us = max(
            0.0, min(self._total_us - self._view_span_us, center_us - self._view_span_us * 0.5)
        )
        self.update()

    def paintEvent(self, event: QPaintEvent) -> None:  # noqa: ARG002
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing, False)
        pal = self._palette()
        mini, main = self._layout_rects()

        # Background
        p.fillRect(self.rect(), pal["bg"])
        p.setPen(QPen(pal["border"], 1))
        p.drawRoundedRect(self.rect().adjusted(0, 0, -1, -1), 6, 6)

        mono_font = QFont("Consolas", 9)
        mono_font.setStyleHint(QFont.StyleHint.Monospace)
        p.setFont(mono_font)

        if not self._record or not self._record.pulses:
            p.setPen(pal["muted"])
            p.drawText(
                self.rect(),
                Qt.AlignmentFlag.AlignCenter,
                "尚未捕获红外波形\n点击左侧「开启红外抓包 (ir_rx start)」后按遥控器，或点击顶部「加载演示波形」体验",
            )
            return

        anns = self._record.analysis.annotations

        # --- 1. Draw Overview Minimap ---
        p.fillRect(mini, pal["panel"])
        p.setPen(QPen(pal["border"], 1))
        p.drawRect(mini)

        p.setPen(pal["muted"])
        p.drawText(QRectF(4, mini.top(), 48, mini.height()), Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignRight, "ALL")

        for ann in anns:
            x0 = mini.left() + (ann.start_us / self._total_us) * mini.width()
            xm = mini.left() + ((ann.start_us + ann.mark_us) / self._total_us) * mini.width()
            col = pal.get(ann.kind, pal["raw"])
            p.fillRect(QRectF(x0, mini.top() + 5, max(1.2, xm - x0), mini.height() - 10), col)
            if ann.index in self._diff_indices:
                p.fillRect(QRectF(x0, mini.top() + 1, max(2.0, xm - x0), 3), QColor("#ef4444"))

        # Minimap viewport rectangle
        vx0 = mini.left() + (self._view_start_us / self._total_us) * mini.width()
        vw = max(8.0, (self._view_span_us / self._total_us) * mini.width())
        vrect = QRectF(vx0, mini.top() + 1, min(vw, mini.right() - vx0), mini.height() - 2)
        p.fillRect(vrect, pal["viewport"])
        p.setPen(QPen(pal["viewport_border"], 1.5))
        p.drawRect(vrect)

        # --- 2. Draw Main Oscilloscope Area ---
        p.fillRect(main, pal["panel"])
        p.setPen(QPen(pal["border"], 1))
        p.drawRect(main)

        # Time gridlines
        grid_step_us = self._pick_grid_step(self._view_span_us)
        first_tick = ((int(self._view_start_us) // grid_step_us) + 1) * grid_step_us
        p.setPen(QPen(pal["grid"], 1, Qt.PenStyle.DashLine))
        t_tick = first_tick
        while t_tick < self._view_start_us + self._view_span_us:
            x = self._us_to_x(float(t_tick), main)
            p.drawLine(QPointF(x, main.top()), QPointF(x, main.bottom()))
            p.setPen(pal["muted"])
            lbl = f"{t_tick / 1000.0:.1f}ms" if grid_step_us >= 1000 else f"{t_tick}us"
            p.drawText(QRectF(x - 28, main.bottom() + 2, 56, 16), Qt.AlignmentFlag.AlignCenter, lbl)
            p.setPen(QPen(pal["grid"], 1, Qt.PenStyle.DashLine))
            t_tick += grid_step_us

        # Vertical trace lanes
        if self._show_rx_inverted:
            tx_top = main.top() + 26.0
            tx_bot = main.top() + main.height() * 0.50
            rx_top = main.top() + main.height() * 0.64
            rx_bot = main.bottom() - 14.0
        else:
            tx_top = main.top() + 28.0
            tx_bot = main.bottom() - 20.0
            rx_top = rx_bot = 0.0

        # Channel labels on left gutter
        p.setPen(pal["bit0"])
        p.drawText(QRectF(4, tx_top, 48, tx_bot - tx_top), Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignRight, "TX\n38kHz")
        if self._show_rx_inverted:
            p.setPen(pal["rx"])
            p.drawText(QRectF(4, rx_top, 48, rx_bot - rx_top), Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignRight, "RX\nGPIO5")

        p.save()
        p.setClipRect(main.adjusted(1, 1, -1, -1))

        view_end_us = self._view_start_us + self._view_span_us
        px_per_us = main.width() / self._view_span_us

        # Draw highlight bands (diff & selected)
        for ann in anns:
            end_us = ann.start_us + ann.mark_us + ann.space_us
            if end_us < self._view_start_us or ann.start_us > view_end_us:
                continue
            x0 = self._us_to_x(float(ann.start_us), main)
            x1 = self._us_to_x(float(end_us), main)
            if ann.index in self._diff_indices:
                p.fillRect(QRectF(x0, main.top(), max(2.0, x1 - x0), main.height()), pal["diff"])
            if ann.index == self._selected_pulse_idx:
                p.fillRect(QRectF(x0, main.top(), max(2.0, x1 - x0), main.height()), pal["select"])

        # Draw TX trace + optional 38 kHz carrier modulation
        for ann in anns:
            end_us = ann.start_us + ann.mark_us + ann.space_us
            if end_us < self._view_start_us or ann.start_us > view_end_us:
                continue
            x0 = self._us_to_x(float(ann.start_us), main)
            xm = self._us_to_x(float(ann.start_us + ann.mark_us), main)
            x1 = self._us_to_x(float(end_us), main)
            col = pal.get(ann.kind, pal["raw"])
            p.setPen(QPen(col, 1.8))

            mark_px = xm - x0
            if self._show_carrier and mark_px >= 6.0:
                # Draw dense vertical 38 kHz carrier cycles inside Mark burst
                carrier_period_px = max(2.4, 26.3 * px_per_us)
                cx = x0
                while cx < xm:
                    hi_end = min(xm, cx + carrier_period_px * 0.35)
                    p.drawLine(QPointF(cx, tx_bot), QPointF(cx, tx_top))
                    p.drawLine(QPointF(cx, tx_top), QPointF(hi_end, tx_top))
                    p.drawLine(QPointF(hi_end, tx_top), QPointF(hi_end, tx_bot))
                    cx += carrier_period_px
                p.drawLine(QPointF(xm, tx_bot), QPointF(x1, tx_bot))
            else:
                p.drawLine(QPointF(x0, tx_bot), QPointF(x0, tx_top))
                p.drawLine(QPointF(x0, tx_top), QPointF(xm, tx_top))
                p.drawLine(QPointF(xm, tx_top), QPointF(xm, tx_bot))
                p.drawLine(QPointF(xm, tx_bot), QPointF(x1, tx_bot))

            # Draw bit/tag labels when zoomed in enough
            slot_px = x1 - x0
            if slot_px >= 26.0:
                p.setPen(col)
                tag = f"{ann.label}={ann.bit_value}" if ann.bit_value is not None else ann.label
                p.drawText(QRectF(x0 + 2, main.top() + 3, slot_px - 2, 18), Qt.AlignmentFlag.AlignLeft, tag)
            if slot_px >= 58.0:
                p.setPen(pal["muted"])
                p.drawText(
                    QRectF(x0 + 2, tx_bot + 1, slot_px - 2, 14),
                    Qt.AlignmentFlag.AlignLeft,
                    f"{ann.mark_us}/{ann.space_us}",
                )

            # Optional GPIO5 active-low RX demodulated trace
            if self._show_rx_inverted:
                p.setPen(QPen(pal["rx"], 1.8))
                p.drawLine(QPointF(x0, rx_top), QPointF(x0, rx_bot))
                p.drawLine(QPointF(x0, rx_bot), QPointF(xm, rx_bot))
                p.drawLine(QPointF(xm, rx_bot), QPointF(xm, rx_top))
                p.drawLine(QPointF(xm, rx_top), QPointF(x1, rx_top))

        # Hover vertical crosshair
        if self._hover_pos is not None and main.contains(self._hover_pos):
            hx = self._hover_pos.x()
            p.setPen(QPen(pal["muted"], 1, Qt.PenStyle.DotLine))
            p.drawLine(QPointF(hx, main.top()), QPointF(hx, main.bottom()))

        p.restore()

        # --- 3. Hover HUD Readout Bar at Bottom ---
        hud_rect = QRectF(56.0, main.bottom() + 14.0, main.width(), 16.0)
        p.setPen(pal["text"])
        if self._hovered_ann is not None:
            a = self._hovered_ann
            bit_txt = f"  bit={a.bit_value}" if a.bit_value is not None else ""
            hud = (
                f"Pulse #{a.index} [{a.label}]{bit_txt}  |  "
                f"Mark: {a.mark_us} us   Space: {a.space_us} us   "
                f"Start: {a.start_us / 1000.0:.2f} ms"
            )
        else:
            zoom_x = self._total_us / max(1.0, self._view_span_us)
            hud = (
                f"滚轮缩放 ({zoom_x:.1f}x) · 左键拖拽平移 · 悬停测脉宽 · 点击脉冲定位字节  |  "
                f"总长 {self._record.analysis.total_duration_us / 1000.0:.1f} ms ({len(anns)} 对)"
            )
        p.drawText(hud_rect, Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter, hud)

    @staticmethod
    def _pick_grid_step(span_us: float) -> int:
        for step in (250, 500, 1000, 2000, 5000, 10000, 20000, 50000):
            if span_us / step <= 12.0:
                return step
        return 50000
