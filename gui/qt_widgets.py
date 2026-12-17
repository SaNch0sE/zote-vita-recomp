"""Qt widgets for pictures from the player's own disc: a drawn spinner, a busy row, the gallery that opens at once and
fills in while the disc is read, the crop box editor.

Copied from the PS2RC 0.2.1 converter (same owner): Spinner, BusyRow, GalleryDialog from its gui/qt_busy.py;
CropCanvas, CropDialog from its gui/qt_widgets.py. Changed: the crop boxes come from ps2rc_vita.disc_art."""
import threading

from PySide6.QtCore import QObject, QRect, QRectF, QSize, Qt, QTimer, Signal
from PySide6.QtGui import QColor, QIcon, QImage, QPainter, QPen, QPixmap
from PySide6.QtWidgets import (QComboBox, QDialog, QDialogButtonBox, QHBoxLayout, QLabel, QListWidget,
                               QListWidgetItem, QProgressBar, QVBoxLayout, QWidget)

import i18n


class Spinner(QWidget):
    """a turning arc drawn with QPainter (no font glyphs), for work whose length is not known yet"""

    def __init__(self, parent=None, size=18):
        super().__init__(parent)
        self.setFixedSize(size, size)
        self.angle = 0
        self.timer = QTimer(self)
        self.timer.timeout.connect(self._step)
        self.timer.start(40)

    def _step(self):
        self.angle = (self.angle + 30) % 360
        self.update()

    def stop(self):
        self.timer.stop()
        self.hide()

    def start(self):
        self.show()
        self.timer.start(40)

    def paintEvent(self, _e):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, True)
        w = self.width()
        pen = QPen(QColor("#3b82f6"), max(2.0, w / 8.0))
        pen.setCapStyle(Qt.RoundCap)
        p.setPen(pen)
        m = w / 6.0
        p.drawArc(QRectF(m, m, w - 2 * m, w - 2 * m), -self.angle * 16, 270 * 16)
        p.end()


class BusyRow(QWidget):
    """spinner + text + a progress bar: busy (no total yet) or counting (done / total)"""

    def __init__(self, parent=None):
        super().__init__(parent)
        lay = QHBoxLayout(self)
        lay.setContentsMargins(0, 0, 0, 0)
        self.spinner = Spinner(self)
        self.text = QLabel("")
        self.bar = QProgressBar()
        self.bar.setRange(0, 0)
        self.bar.setMaximumWidth(220)
        self.bar.setTextVisible(False)
        lay.addWidget(self.spinner)
        lay.addWidget(self.text, 1)
        lay.addWidget(self.bar)

    def set(self, text, done=None, total=None):
        self.spinner.start()
        self.bar.show()
        self.text.setText(text)
        if total:
            self.bar.setRange(0, total)
            self.bar.setValue(done or 0)
        else:
            self.bar.setRange(0, 0)

    def finish(self, text=""):
        self.spinner.stop()
        self.bar.hide()
        self.text.setText(text)


class _Previews(QObject):
    ready = Signal(str, QImage)


class GalleryDialog(QDialog):
    """pictures from the player's own disc (ps2rc_vita.disc_art): opens at once; pictures arrive while the disc is read
    (add_art), thumbnails are decoded and scaled in a worker thread; a category filter"""

    def __init__(self, parent, arts, lang="en", busy=False):
        super().__init__(parent)
        self.lang = lang
        self.setWindowTitle(i18n.tr("gal.h", lang))
        self.arts, self.chosen, self.cancelled = [], None, False
        lay = QVBoxLayout(self)
        top = QHBoxLayout()
        top.addWidget(QLabel(i18n.tr("gal.show", lang)))
        self.filter = QComboBox()
        self.filter.addItem(i18n.tr("gal.all", lang), "")
        self.filter.currentIndexChanged.connect(self._fill)
        top.addWidget(self.filter)
        top.addStretch(1)
        lay.addLayout(top)
        self.busy = BusyRow()
        lay.addWidget(self.busy)
        self.list = QListWidget()
        self.list.setViewMode(QListWidget.IconMode)
        self.list.setIconSize(QSize(160, 120))
        self.list.setResizeMode(QListWidget.Adjust)
        self.list.setMovement(QListWidget.Static)
        self.list.setSpacing(6)
        self.list.setMinimumSize(720, 420)
        self.list.itemDoubleClicked.connect(lambda _i: self._ok())
        lay.addWidget(self.list)
        lay.addWidget(QLabel(i18n.tr("gal.note", lang)))
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.button(QDialogButtonBox.Ok).setText(i18n.tr("gal.use", lang))
        bb.button(QDialogButtonBox.Cancel).setText(i18n.tr("crop.cancel", lang))
        bb.accepted.connect(self._ok)
        bb.rejected.connect(self._cancel)
        lay.addWidget(bb)
        self._placeholder = QPixmap(160, 120)
        self._placeholder.fill(QColor("#2a2f3a"))
        self._icons = {}
        self._previews = _Previews()
        self._previews.ready.connect(self._preview_ready)
        self._queue, self._worker = [], None
        for a in arts:
            self.add_art(a)
        if busy:
            self.busy.set(i18n.tr("gal.reading_n", lang, len(self.arts)))
        else:
            self.finish_reading()

    def add_art(self, a):
        self.arts.append(a)
        if a.category in ("loading", "title", "background", "logo", "other") and self.filter.findData(a.category) < 0:
            self.filter.addItem(i18n.tr("gal." + a.category, self.lang), a.category)
        self.busy.set(i18n.tr("gal.reading_n", self.lang, len(self.arts)))
        if not self.filter.currentData() or self.filter.currentData() == a.category:
            self._add_item(a)
        self._queue.append(a.path)
        self._kick()

    def finish_reading(self, text=None):
        self.busy.finish(text if text is not None else i18n.tr("gal.count", self.lang, len(self.arts)))

    def _add_item(self, a):
        icon = self._icons.get(a.path) or QIcon(self._placeholder)
        it = QListWidgetItem(icon, "%s\n%dx%d" % (a.name, a.width, a.height))
        it.setData(Qt.UserRole, a)
        self.list.addItem(it)
        if self.list.count() == 1:
            self.list.setCurrentRow(0)

    def _kick(self):
        """thumbnails off the window's thread (QImage is thread-safe, QPixmap is made in the window's thread)"""
        if self._worker is not None and self._worker.is_alive():
            return

        def work():
            while self._queue and not self.cancelled:
                path = self._queue.pop(0)
                img = QImage(path)
                if not img.isNull():
                    try:
                        self._previews.ready.emit(path, img.scaled(160, 120, Qt.KeepAspectRatio,
                                                                 Qt.SmoothTransformation))
                    except RuntimeError:       # the dialog was closed meanwhile
                        return
        self._worker = threading.Thread(target=work, daemon=True)
        self._worker.start()

    def _preview_ready(self, path, img):
        icon = QIcon(QPixmap.fromImage(img))
        self._icons[path] = icon
        for i in range(self.list.count()):
            it = self.list.item(i)
            if it.data(Qt.UserRole).path == path:
                it.setIcon(icon)

    def _fill(self):
        cat = self.filter.currentData()
        self.list.clear()
        for a in self.arts:
            if not cat or a.category == cat:
                self._add_item(a)

    def _ok(self):
        it = self.list.currentItem()
        if it is not None:
            self.chosen = it.data(Qt.UserRole)
            self.cancelled = True
            self.accept()

    def _cancel(self):
        self.cancelled = True
        self.reject()

    def closeEvent(self, e):
        self.cancelled = True
        super().closeEvent(e)


class CropCanvas(QWidget):
    changed = Signal()

    def __init__(self, image, out_size, box, parent=None):
        super().__init__(parent)
        from ps2rc_vita.disc_art import default_box, clamp_box
        self._default, self._clamp = default_box, clamp_box
        self.img = image                                   # QImage, full size
        self.out_w, self.out_h = out_size
        sw, sh = image.width(), image.height()
        self.scale = min(640.0 / sw, 400.0 / sh, 4.0)
        self.setFixedSize(max(1, int(sw * self.scale)), max(1, int(sh * self.scale)))
        self.box = list(clamp_box(box, sw, sh, *out_size)) if box else list(default_box(sw, sh, *out_size))
        self._mode, self._last = None, None

    def reset(self):
        self.box = list(self._default(self.img.width(), self.img.height(), self.out_w, self.out_h))
        self.update()
        self.changed.emit()

    def paintEvent(self, _e):
        p = QPainter(self)
        p.setRenderHint(QPainter.SmoothPixmapTransform, True)
        p.drawImage(self.rect(), self.img)
        s = self.scale
        x0, y0, x1, y1 = (v * s for v in self.box)
        p.fillRect(QRectF(0, 0, self.width(), y0), QColor(0, 0, 0, 110))
        p.fillRect(QRectF(0, y1, self.width(), self.height() - y1), QColor(0, 0, 0, 110))
        p.fillRect(QRectF(0, y0, x0, y1 - y0), QColor(0, 0, 0, 110))
        p.fillRect(QRectF(x1, y0, self.width() - x1, y1 - y0), QColor(0, 0, 0, 110))
        p.setPen(QPen(QColor("#ffd400"), 2))
        p.drawRect(QRectF(x0, y0, x1 - x0, y1 - y0))
        for cx, cy in ((x0, y0), (x1, y0), (x0, y1), (x1, y1)):
            p.fillRect(QRectF(cx - 4, cy - 4, 8, 8), QColor("#ffd400"))
        p.end()

    def mousePressEvent(self, e):
        s = self.scale
        x, y = e.position().x() / s, e.position().y() / s
        x0, y0, x1, y1 = self.box
        tol = 10 / s
        self._mode = None
        for name, (cx, cy) in {"nw": (x0, y0), "ne": (x1, y0), "sw": (x0, y1), "se": (x1, y1)}.items():
            if abs(x - cx) <= tol and abs(y - cy) <= tol:
                self._mode = name
        if self._mode is None and x0 <= x <= x1 and y0 <= y <= y1:
            self._mode = "move"
        self._last = (x, y)

    def mouseMoveEvent(self, e):
        if not self._mode:
            return
        s = self.scale
        x, y = e.position().x() / s, e.position().y() / s
        x0, y0, x1, y1 = self.box
        W, H = self.img.width(), self.img.height()
        if self._mode == "move":
            dx, dy = x - self._last[0], y - self._last[1]
            self._last = (x, y)
            w, h = x1 - x0, y1 - y0
            nx0, ny0 = min(max(0, x0 + dx), W - w), min(max(0, y0 + dy), H - h)
            self.box = [nx0, ny0, nx0 + w, ny0 + h]
        else:
            ax = x1 if "w" in self._mode else x0
            ay = y1 if "n" in self._mode else y0
            w = max(8.0, abs(x - ax))
            h = w * self.out_h / self.out_w
            nx0 = ax - w if "w" in self._mode else ax
            ny0 = ay - h if "n" in self._mode else ay
            if nx0 < 0 or ny0 < 0 or nx0 + w > W or ny0 + h > H:
                return
            self.box = [nx0, ny0, nx0 + w, ny0 + h]
        self.update()
        self.changed.emit()

    def wheelEvent(self, e):
        x0, y0, x1, y1 = self.box
        f = 0.9 if e.angleDelta().y() > 0 else 1.1
        cx, cy, w = (x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) * f
        h = w * self.out_h / self.out_w
        self.box = list(self._clamp((cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2), self.img.width(),
                                    self.img.height(), self.out_w, self.out_h))
        self.update()
        self.changed.emit()


class CropDialog(QDialog):
    """the picture with a frame of the slot's aspect; .result = box in source pixels"""

    def __init__(self, parent, image, out_size, box, lang="en", title=""):
        super().__init__(parent)
        self.setWindowTitle(title)
        self.result_box = None
        lay = QVBoxLayout(self)
        lay.addWidget(QLabel(i18n.tr("crop.h", lang)))
        row = QHBoxLayout()
        self.canvas = CropCanvas(image, out_size, box)
        row.addWidget(self.canvas)
        side = QVBoxLayout()
        self.pv = QLabel()
        pw = 200 if out_size[0] > 160 else out_size[0] * 2
        self.pv_size = QSize(pw, max(1, int(pw * out_size[1] / out_size[0])))
        self.pv.setFixedSize(self.pv_size)
        side.addWidget(self.pv)
        side.addWidget(QLabel("%dx%d" % out_size))
        side.addStretch(1)
        row.addLayout(side)
        lay.addLayout(row)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel | QDialogButtonBox.Reset)
        bb.button(QDialogButtonBox.Ok).setText(i18n.tr("crop.ok", lang))
        bb.button(QDialogButtonBox.Cancel).setText(i18n.tr("crop.cancel", lang))
        bb.button(QDialogButtonBox.Reset).setText(i18n.tr("crop.reset", lang))
        bb.button(QDialogButtonBox.Reset).clicked.connect(self.canvas.reset)
        bb.accepted.connect(self._ok)
        bb.rejected.connect(self.reject)
        lay.addWidget(bb)
        self.canvas.changed.connect(self._preview)
        self._preview()

    def _preview(self):
        b = [int(round(v)) for v in self.canvas.box]
        part = self.canvas.img.copy(QRect(b[0], b[1], b[2] - b[0], b[3] - b[1]))
        self.pv.setPixmap(QPixmap.fromImage(part).scaled(self.pv_size, Qt.IgnoreAspectRatio, Qt.SmoothTransformation))

    def _ok(self):
        self.result_box = [int(round(v)) for v in self.canvas.box]
        self.accept()
