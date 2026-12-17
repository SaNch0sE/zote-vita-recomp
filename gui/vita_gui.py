"""PS2RC-Vita converter window (Qt for Python / PySide6 6.11.2), the wizard of the PS2RC 0.2.1 converter retargeted to
the PS Vita: Start -> Disc -> Output (+ VitaShell FTP) -> LiveArea -> Settings -> Controls -> Convert.

    python gui/vita_gui.py            (the app's launcher runs gui/run_gui.py, which starts this)

The conversion runs in a worker thread (ps2rc_vita.pipeline.VitaConversion); its progress events come back through a
Qt signal. Settings of the window: %APPDATA%/PS2RC-Vita/gui.json (atomic JSON). No game data is shown or kept here
except what the player picks; pictures the player picks are converted to 8-bit palette PNGs in
%LOCALAPPDATA%/PS2RC-Vita/assets."""
import json
import os
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, ROOT)
sys.path.insert(0, HERE)

from PySide6.QtCore import QObject, QRectF, Qt, QTimer, Signal                         # noqa: E402
from PySide6.QtGui import QAction, QColor, QFont, QImage, QPainter, QPainterPath, QPen, QPixmap   # noqa: E402
from PySide6.QtWidgets import (QApplication, QCheckBox, QComboBox, QFileDialog, QFormLayout, QFrame,   # noqa: E402
                               QGridLayout, QGroupBox, QHBoxLayout, QLabel, QLineEdit, QMainWindow, QMessageBox,
                               QPlainTextEdit, QProgressBar, QPushButton, QScrollArea, QSlider, QSpinBox,
                               QStackedWidget, QVBoxLayout, QWidget)

import i18n                       # noqa: E402
import qt_wheel                   # noqa: E402
import ps2rc_vita                 # noqa: E402
from ps2rc_vita import package as vpackage   # noqa: E402
from ps2rc_vita import disc_art              # noqa: E402
from ps2rc_vita import applog                # noqa: E402
from qt_widgets import CropDialog, GalleryDialog  # noqa: E402

ps2rc_vita.bootstrap()
from ps2rc_vita import pipeline as vpipe       # noqa: E402
from ps2rc_vita import settings as vsettings   # noqa: E402
from ps2rc.convert.steps import ConvertError, Progress   # noqa: E402



def default_pack():
    """the game pack before a disc is identified: the first public Vita pack file of ps2rc_vita/packs"""
    names = sorted(f[:-5] for f in os.listdir(ps2rc_vita.PACKS) if f.endswith(".toml") and not f.endswith(".private.toml"))
    return names[0] if names else None
SLOTS = ("icon0", "bg", "startup", "pic0")


def appdata(*parts, local=False):
    base = os.environ.get("LOCALAPPDATA" if local else "APPDATA") or os.path.expanduser("~")
    d = os.path.join(base, "PS2RC-Vita", *parts)
    os.makedirs(d, exist_ok=True)
    return d


SETTINGS = os.path.join(appdata(), "gui.json")


def load_settings(path=SETTINGS):
    try:
        with open(path, encoding="utf-8") as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


def save_settings(d, path=SETTINGS):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(d, f, indent=1, ensure_ascii=False)
    os.replace(tmp, path)


def system_lang():
    from PySide6.QtCore import QLocale
    for code in QLocale.system().uiLanguages():
        if code.lower().startswith("ru"):
            return "ru"
    return "en"


def human_secs(s):
    s = int(s)
    return "%d:%02d" % (s // 60, s % 60) if s < 3600 else "%d:%02d:%02d" % (s // 3600, s % 3600 // 60, s % 60)


class Bridge(QObject):
    event = Signal(object)
    finished = Signal(object, object)          # (result or None, error text or None)
    ident = Signal(str, object, object)        # (source, result, error)
    ftp = Signal(bool, str)
    art = Signal(object)                       # a picture read from the player's disc (disc_art.Art)
    art_done = Signal(object, object)          # ([Art], error text or None)


def to_livearea_png(src, slot, dst, crop=True, box=None):
    """any picture Qt can read -> the slot's size, 8-bit palette PNG (LiveArea) -> dst; raises ValueError"""
    return disc_art.render_slot(src, slot, dst, crop, box)


class Preview(QWidget):
    """approximate LiveArea page drawn from exactly the PNGs that go into the package"""

    def __init__(self):
        super().__init__()
        self.setMinimumSize(480, 272)
        self.imgs, self.title = {}, ""

    def set(self, imgs, title):
        self.imgs, self.title = imgs, title
        self.update()

    def paintEvent(self, _e):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        sc = min(self.width() / 960.0, self.height() / 544.0)
        p.translate((self.width() - 960 * sc) / 2, (self.height() - 544 * sc) / 2)
        p.scale(sc, sc)
        p.fillRect(QRectF(0, 0, 960, 544), QColor(20, 20, 24))
        if self.imgs.get("bg"):
            p.drawImage(QRectF(60, 30, 840, 500), self.imgs["bg"])
        gate = QRectF(480 - 140, 290, 280, 158)
        if self.imgs.get("startup"):
            p.drawImage(gate, self.imgs["startup"])
        p.setPen(QPen(QColor(255, 255, 255, 200), 3))
        p.drawRoundedRect(gate, 8, 8)
        if self.imgs.get("icon0"):
            path = QPainterPath()
            path.addEllipse(QRectF(90, 60, 128, 128))
            p.save()
            p.setClipPath(path)
            p.drawImage(QRectF(90, 60, 128, 128), self.imgs["icon0"])
            p.restore()
            p.drawEllipse(QRectF(90, 60, 128, 128))
        f = QFont(self.font())
        f.setPointSizeF(16)
        p.setFont(f)
        p.setPen(QColor(255, 255, 255))
        p.drawText(QRectF(240, 100, 640, 60), Qt.AlignLeft | Qt.AlignVCenter, self.title)
        p.end()


class VitaPad(QWidget):
    """front screen and rear pad with the touch zones of the current controls settings (svc_pad 065 scheme)"""

    def __init__(self, get):
        super().__init__()
        self.get = get
        self.setMinimumSize(520, 200)

    def paintEvent(self, _e):
        v = self.get()
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        w = (self.width() - 30) / 2.0
        h = min(self.height() - 30, w * 1088 / 1920.0)
        for i, (name, front) in enumerate(((i18n.tr("ctl.front", self.parent_lang()), True),
                                           (i18n.tr("ctl.rear", self.parent_lang()), False))):
            x0 = 10 + i * (w + 10)
            r = QRectF(x0, 20, w, h)
            p.setPen(QPen(QColor(120, 120, 130), 2))
            p.drawRoundedRect(r, 10, 10)
            p.drawText(QRectF(x0, 0, w, 18), Qt.AlignCenter, name)
            if v.get("pad_layout", "1") == "0":
                if not front:
                    self._zones(p, r, 0, True, ("L2", "R2"))
                    self._zones(p, r, 0, False, ("L3", "R3"))
                continue
            m = int(v.get("touch_x_margin", "100") or 0) / 1920.0 * w
            trig_front = v.get("front_touch_triggers", "0") == "1"
            l3_front = v.get("pad_touch_l3r3", "front") != "rear"
            if trig_front == front:
                self._zones(p, r, m, True, ("L2", "R2"))
            if l3_front == front:
                self._zones(p, r, m if front else 0, False, ("L3", "R3"))
        p.end()

    def parent_lang(self):
        w = self.window()
        return getattr(w, "lang", "en")

    def _zones(self, p, r, margin, top, names):
        y = r.top() if top else r.center().y()
        hh = r.height() / 2
        for j, n in enumerate(names):
            x = r.left() + margin if j == 0 else r.center().x()
            ww = r.width() / 2 - margin
            z = QRectF(x, y, ww, hh)
            p.fillRect(z.adjusted(3, 3, -3, -3), QColor(64, 160, 255, 70))
            p.setPen(QColor(64, 160, 255))
            p.drawText(z, Qt.AlignCenter, n)


class App(QMainWindow):
    def __init__(self, settings_path=None):
        super().__init__()
        self.settings_path = settings_path or SETTINGS
        self.st = load_settings(self.settings_path)
        self.lang = self.st.get("lang_choice") or "en"          # English unless the player picked another
        applog.write("window: language %s, settings %s" % (self.lang, self.settings_path))
        self.bridge = Bridge()
        self.bridge.event.connect(self._on_event)
        self.bridge.finished.connect(self._on_finished)
        self.bridge.ident.connect(self._identified)
        self.bridge.ftp.connect(self._ftp_tested)
        self.bridge.art.connect(self._art_item)
        self.bridge.art_done.connect(self._art_done)
        self.pack = default_pack()
        self.vpack = vpipe.load_vita_pack(self.pack)
        self.source = self.st.get("source") or ""
        self.ident = None
        self.values = dict(self.st.get("values") or {})
        self.assets = {k: v for k, v in (self.st.get("assets") or {}).items() if v and os.path.exists(v)}
        # where each slot's picture came from: {slot: {kind: file / disc, src: picture, name, box}}
        self.slot_src = {k: v for k, v in (self.st.get("slot_src") or {}).items() if k in self.assets}
        self.arts, self.arts_source, self.art_reading, self.gallery, self.art_partial = None, None, False, None, []
        self.art_msg = ""
        self.conv = None
        self.running = False
        self.setWindowTitle(self.t("app"))
        self.resize(980, 640)
        self.setMinimumSize(860, 560)
        self.stack = QStackedWidget()
        self.setCentralWidget(self.stack)
        self._menu()
        self.show_page("home")

    # --- helpers -----------------------------------------------------------------------------------------------
    def t(self, key, *a):
        return i18n.tr(key, self.lang, *a)

    def _save(self):
        self.st.update(source=self.source, values=self.values, assets=self.assets, slot_src=self.slot_src,
                       lang_choice=self.st.get("lang_choice"))
        try:
            save_settings(self.st, self.settings_path)
        except OSError:
            pass

    def _thread(self, fn, *a):
        th = threading.Thread(target=fn, args=a, daemon=True)
        th.start()
        return th

    def _menu(self):
        mb = self.menuBar()
        mb.clear()
        v = mb.addMenu(self.t("menu.view"))
        sz = v.addMenu(self.t("menu.size"))
        for code in ("small", "normal", "large"):
            a = QAction(self.t("size." + code), self)
            a.triggered.connect(lambda _c=False, c=code: self._set_size(c))
            sz.addAction(a)
        lg = v.addMenu(self.t("lang"))
        for code, name in i18n.LANGS:
            a = QAction(name, self)
            a.triggered.connect(lambda _c=False, c=code: self._set_lang(c))
            lg.addAction(a)
        h = mb.addMenu(self.t("menu.help"))
        for key, fn in (("menu.about", self._about), ("menu.update", self._check_update),
                        ("menu.log", self._open_log), ("menu.licences", self._licences)):
            a = QAction(self.t(key), self)
            a.triggered.connect(fn)
            h.addAction(a)
        self._apply_size()

    def _set_size(self, code):
        self.st["size"] = code
        self._apply_size()
        self._save()

    def _apply_size(self):
        f = QApplication.font()
        base = 9.0
        f.setPointSizeF(base + {"small": -1, "normal": 0, "large": 2}.get(self.st.get("size", "normal"), 0))
        QApplication.instance().setFont(f)

    def _set_lang(self, code):
        code = code or "en"
        if code == self.lang and self.st.get("lang_choice") == code:
            return
        self.st["lang_choice"] = code
        self.lang = code
        applog.write("window: language %s" % code)
        self._save()
        self._menu()
        self.setWindowTitle(self.t("app"))
        self.show_page(getattr(self, "page", "home"))

    def _open_log(self):
        p = applog.path()
        if os.name == "nt" and os.path.exists(p):
            os.startfile(p)

    def _about(self):
        QMessageBox.information(self, self.t("menu.about"), self.t("about.text", ps2rc_vita.VERSION))

    def _licences(self):
        d = os.path.join(HERE, "licenses")
        if os.name == "nt" and os.path.isdir(d):
            os.startfile(d)

    def _check_update(self):
        def work():
            try:
                import updater
                rel, err = updater.check(ps2rc_vita.VERSION)
                if err:
                    raise RuntimeError(err)
                newer = rel is not None and updater.is_newer(rel.tag or rel.version, ps2rc_vita.VERSION)
                msg = self.t("upd.new", rel.version, rel.page) if newer else self.t("upd.none", ps2rc_vita.VERSION)
            except Exception as e:                       # network, API, parse: shown as text
                msg = self.t("upd.err", e)
            self.bridge.event.emit(("upd", msg))
        self._thread(work)

    # --- page frame ----------------------------------------------------------------------------------------------
    def show_page(self, page):
        self.page = page
        old = self.stack.currentWidget()
        w = QWidget()
        self.lay = QVBoxLayout(w)
        self.lay.setContentsMargins(18, 12, 18, 12)
        getattr(self, "_page_" + page)()
        self.stack.addWidget(w)
        self.stack.setCurrentWidget(w)
        if old is not None:
            self.stack.removeWidget(old)
            old.deleteLater()

    def _header(self, idx, title, sub=""):
        steps = self.t("steps")
        bar = QLabel("  >  ".join(("<b>%s</b>" % s) if i == idx else s for i, s in enumerate(steps)))
        bar.setTextFormat(Qt.RichText)
        self.lay.addWidget(bar)
        h = QLabel(title)
        f = h.font()
        f.setPointSizeF(f.pointSizeF() + 2)
        f.setBold(True)
        h.setFont(f)
        self.lay.addWidget(h)
        if sub:
            s = QLabel(sub)
            s.setWordWrap(True)
            self.lay.addWidget(s)

    def _nav(self, back=None, nxt=None, next_ok=True, stretch=True, go=None):
        """Start page, < Back and, at the right, Next > - or on the last step the main action (go = (text, fn)),
        bold and the default button, where Next is on the other steps"""
        row = QHBoxLayout()
        home = QPushButton(self.t("home"))
        home.clicked.connect(lambda: self.show_page("home"))
        row.addWidget(home)
        row.addStretch(1)
        if back:
            b = QPushButton(self.t("back"))
            b.clicked.connect(lambda: self.show_page(back))
            row.addWidget(b)
        if nxt:
            self.next_btn = QPushButton(self.t("next"))
            self.next_btn.setEnabled(next_ok)
            self.next_btn.clicked.connect(lambda: self.show_page(nxt))
            row.addWidget(self.next_btn)
        if go:
            self.go = QPushButton(go[0])
            f = QApplication.font()
            f.setBold(True)
            self.go.setFont(f)
            self.go.setDefault(True)
            self.go.setMinimumWidth(140)
            self.go.clicked.connect(go[1])
            row.addWidget(self.go)
        if stretch:
            self.lay.addStretch(1)
        self.lay.addLayout(row)

    # --- pages ------------------------------------------------------------------------------------------------
    def _page_home(self):
        top = QHBoxLayout()
        h = QLabel(self.t("home.h"))
        f = h.font()
        f.setPointSizeF(f.pointSizeF() + 2)
        f.setBold(True)
        h.setFont(f)
        top.addWidget(h)
        top.addStretch(1)
        top.addWidget(QLabel("Language / \u042f\u0437\u044b\u043a:"))       # both, whatever is shown
        self.lang_box = QComboBox()
        for code, name in i18n.LANGS:
            self.lang_box.addItem(name, code)
        self.lang_box.setCurrentIndex(max(0, self.lang_box.findData(self.lang)))
        self.lang_box.currentIndexChanged.connect(lambda _i: self._set_lang(self.lang_box.currentData()))
        top.addWidget(self.lang_box)
        self.lay.addLayout(top)
        self.lay.addWidget(QLabel(self.t("home.sub")))
        for key, page in (("home.convert", "disc"), ("home.check", "check")):
            b = QPushButton("%s\n%s" % (self.t(key), self.t(key + ".sub")))
            b.setMinimumHeight(64)
            b.clicked.connect(lambda _c=False, pg=page: self.show_page(pg))
            self.lay.addWidget(b)
        self.lay.addWidget(QLabel(self.t("home.needs")))
        self.lay.addStretch(1)
        self.lay.addWidget(QLabel(self.t("home.version", ps2rc_vita.VERSION)))

    def _page_disc(self):
        self._header(0, self.t("disc.h"), self.t("disc.sub"))
        b = QPushButton(self.t("disc.pick"))
        b.clicked.connect(self._pick_disc)
        self.lay.addWidget(b, 0, Qt.AlignLeft)
        self.disc_lbl = QLabel(self.source or self.t("disc.none"))
        self.disc_lbl.setWordWrap(True)
        self.lay.addWidget(self.disc_lbl)
        self.disc_res = QLabel("")
        self.disc_res.setWordWrap(True)
        self.lay.addWidget(self.disc_res)
        self._nav(None, "output", next_ok=bool(self.ident))
        if self.source and not self.ident:
            self._identify_async(self.source)
        elif self.ident:
            self._show_ident()

    def _pick_disc(self):
        p, _f = QFileDialog.getOpenFileName(self, self.t("disc.pick"), os.path.dirname(self.source or ""),
                                            "%s (*.iso *.bin *.img);;* (*)" % self.t("disc.types"))
        if p:
            self.source, self.ident = p, None
            self._save()
            self.disc_lbl.setText(p)
            self._identify_async(p)

    def _identify_async(self, src):
        self.disc_res.setText(self.t("disc.checking"))
        self.next_btn.setEnabled(False)

        def work():
            try:
                from ps2rc.convert import disc as discmod
                from ps2rc.convert.identify import identify
                d = discmod.open_disc(src, None)
                try:
                    r = identify(d, ps2rc_vita.SRC, None)
                    res = {"serial": r.serial, "region": r.region, "version": r.version, "pack": r.pack.name}
                finally:
                    d.close()
                if vpipe.load_vita_pack(res["pack"]) is None:
                    raise ValueError(i18n.ERRORS["no_pack"])
                self.bridge.ident.emit(src, res, None)
            except Exception as e:
                self.bridge.ident.emit(src, None, getattr(e, "message", None) or str(e))
        self._thread(work)

    def _identified(self, src, res, err):
        if src != self.source:
            return
        self.ident = res
        if res:
            applog.write("disc: %s -> %s %s %s, pack %s" % (src, res["serial"], res["region"], res["version"],
                                                            res["pack"]))
            self.pack, self.vpack = res["pack"], vpipe.load_vita_pack(res["pack"])
            self._auto_art()
        else:
            applog.write("disc: %s -> not supported: %s" % (src, err))
        if self.page != "disc":
            return
        if res:
            self._show_ident()
        else:
            self.disc_res.setText(self.t("disc.bad", err))

    def _show_ident(self):
        r = self.ident
        self.disc_res.setText(self.t("disc.ok", r["serial"], r["region"], r["version"]))
        self.next_btn.setEnabled(True)

    def _page_output(self):
        self._header(1, self.t("out.h"), self.t("out.sub"))
        row = QHBoxLayout()
        row.addWidget(QLabel(self.t("out.pc")))
        self.out_edit = QLineEdit(self.st.get("out") or os.path.join(os.path.expanduser("~"), "PS2RC-Vita"))
        self.out_edit.textChanged.connect(self._out_changed)
        row.addWidget(self.out_edit, 1)
        b = QPushButton(self.t("out.browse"))
        b.clicked.connect(self._pick_out)
        row.addWidget(b)
        self.lay.addLayout(row)
        self.out_target = QLabel("")
        self.lay.addWidget(self.out_target)
        g = QGroupBox()
        gl = QVBoxLayout(g)
        self.ftp_box = QCheckBox(self.t("out.ftp"))
        self.ftp_box.setChecked(bool(self.st.get("ftp_on")))
        gl.addWidget(self.ftp_box)
        s = QLabel(self.t("out.ftp.sub"))
        s.setWordWrap(True)
        gl.addWidget(s)
        r2 = QHBoxLayout()
        r2.addWidget(QLabel(self.t("out.ftp.ip")))
        self.ftp_ip = QLineEdit(self.st.get("ftp_ip", ""))
        r2.addWidget(self.ftp_ip)
        r2.addWidget(QLabel(self.t("out.ftp.port")))
        self.ftp_port = QSpinBox()
        self.ftp_port.setRange(1, 65535)
        self.ftp_port.setValue(int(self.st.get("ftp_port", 1337)))
        r2.addWidget(self.ftp_port)
        tb = QPushButton(self.t("out.ftp.test"))
        tb.clicked.connect(self._ftp_test)
        r2.addWidget(tb)
        gl.addLayout(r2)
        self.ftp_res = QLabel("")
        self.ftp_res.setWordWrap(True)
        gl.addWidget(self.ftp_res)
        self.lay.addWidget(g)
        for w in (self.ftp_box,):
            w.toggled.connect(self._out_changed)
        self.ftp_ip.textChanged.connect(self._out_changed)
        self._nav("disc", "livearea")
        self._out_changed()

    def _pick_out(self):
        d = QFileDialog.getExistingDirectory(self, self.t("out.browse"), self.out_edit.text())
        if d:
            self.out_edit.setText(d)

    def _folder(self):
        serial = "".join(c for c in (self.ident or {}).get("serial", "") if c.isalnum())
        return os.path.join(self.st.get("out", ""), "PS2RC-Vita_" + serial)

    def _out_changed(self, *_a):
        out = self.out_edit.text().strip()
        self.st.update(out=out, ftp_on=self.ftp_box.isChecked(), ftp_ip=self.ftp_ip.text().strip(),
                       ftp_port=self.ftp_port.value())
        self._save()
        ok = bool(out)
        self.out_target.setText(self.t("out.target", self._folder()) if ok else self.t("out.need"))
        if hasattr(self, "next_btn"):
            self.next_btn.setEnabled(ok and (not self.ftp_box.isChecked() or bool(self.ftp_ip.text().strip())))

    def _ftp_test(self):
        self.ftp_res.setText(self.t("out.ftp.testing"))
        ip, port = self.ftp_ip.text().strip(), self.ftp_port.value()

        def work():
            from ps2rc_vita import ftp_install
            ok, text = ftp_install.test(ip, port)
            self.bridge.ftp.emit(ok, text)
        self._thread(work)

    def _ftp_tested(self, ok, text):
        if self.page == "output":
            self.ftp_res.setText(text)

    # LiveArea
    def _page_livearea(self):
        self._header(2, self.t("la.h"), self.t("la.sub"))
        top = QHBoxLayout()
        left = QVBoxLayout()
        form = QFormLayout()
        form.setRowWrapPolicy(QFormLayout.WrapAllRows)          # slot names above their buttons: nothing cut
        self.title_edit = QLineEdit(self.st.get("title") or self.vpack["app"]["title"])
        self.title_edit.textChanged.connect(self._look_changed)
        form.addRow(self.t("la.title"), self.title_edit)
        self.title_note = QLabel("")
        form.addRow("", self.title_note)
        self.slot_lbl, self.disc_btns = {}, []
        for slot in SLOTS:
            r = QHBoxLayout()
            lbl = QLabel(self._slot_text(slot))
            self.slot_lbl[slot] = lbl
            r.addWidget(lbl, 1)
            b = QPushButton(self.t("la.file"))
            b.clicked.connect(lambda _c=False, s=slot: self._slot_pick(s))
            r.addWidget(b)
            d = QPushButton(self.t("la.from_disc"))
            d.clicked.connect(lambda _c=False, s=slot: self._slot_from_disc(s))
            self.disc_btns.append(d)
            r.addWidget(d)
            k = QPushButton(self.t("la.crop"))
            k.clicked.connect(lambda _c=False, s=slot: self._slot_crop(s))
            r.addWidget(k)
            c = QPushButton("x")
            c.setFixedWidth(28)
            c.clicked.connect(lambda _c=False, s=slot: self._slot_clear(s))
            r.addWidget(c)
            form.addRow(self.t("la.slot." + slot), r)
        left.addLayout(form)
        self.crop_box = QCheckBox(self.t("la.fit"))
        self.crop_box.setChecked(self.st.get("crop", True))
        left.addWidget(self.crop_box)
        can = disc_art.available(self.vpack)
        self.disc_art = QCheckBox(self.t("la.disc") if can else "%s %s" % (self.t("la.disc"), self.t("la.disc.na")))
        self.disc_art.setChecked(bool(can and self._art_on()))
        self.disc_art.setEnabled(can)          # needs the pack's facts for this disc ([livearea_art])
        self.disc_art.toggled.connect(self._disc_art_toggled)
        left.addWidget(self.disc_art)
        n = QLabel(self.t("la.disc.sub"))
        n.setWordWrap(True)
        left.addWidget(n)
        self.art_note = QLabel(self.art_msg)
        self.art_note.setWordWrap(True)
        left.addWidget(self.art_note)
        rb = QPushButton(self.t("la.reset"))
        rb.clicked.connect(self._reset_look)
        left.addWidget(rb, 0, Qt.AlignLeft)
        left.addStretch(1)
        top.addLayout(left, 1)
        right = QVBoxLayout()
        right.addWidget(QLabel(self.t("la.preview")))
        self.preview = Preview()
        right.addWidget(self.preview, 1)
        top.addLayout(right, 1)
        self.lay.addLayout(top, 1)
        self.la_err = QLabel("")
        self.lay.addWidget(self.la_err)
        self._nav("output", "settings")
        self._disc_buttons()
        self._look_changed()
        self._auto_art()

    def _slot_text(self, slot):
        info = self.slot_src.get(slot) or {}
        if slot not in self.assets:
            return self.t("la.none") if slot == "pic0" else self.t("la.default")
        if info.get("kind") == "disc":
            return self.t("la.disc.slot", info.get("name", ""))
        return info.get("name") or os.path.basename(self.assets[slot])

    def _on_la(self):
        return getattr(self, "page", None) == "livearea" and hasattr(self, "slot_lbl")

    def _art_on(self):
        """pictures from the player's disc: on unless the player turned them off"""
        return self.st.get("disc_art", True) is not False

    def _art_say(self, text):
        self.art_msg = text
        if self._on_la():
            self.art_note.setText(text)

    def _auto_art(self):
        """a supported disc with pictures in its pack and the option on: read them now (once per disc); the
        suggested ones go into the slots the player left empty"""
        if not (self._art_on() and self.ident and disc_art.available(self.vpack) and self.source):
            return
        if self.arts_source == self.source and (self.arts is not None or self.art_reading):
            return
        for slot in [k for k, v in self.slot_src.items() if v.get("kind") == "disc"]:
            self._slot_clear(slot)                       # pictures of another disc
        self.st["art_apply"] = True
        self._read_art()

    def _disc_buttons(self):
        on = self.disc_art.isChecked() and disc_art.available(self.vpack)
        for b in self.disc_btns:
            b.setEnabled(on)

    def _slot_pick(self, slot):
        p, _f = QFileDialog.getOpenFileName(self, self.t("la.file"), "", "Images (*.png *.jpg *.jpeg *.bmp *.gif "
                                                                          "*.webp);;* (*)")
        if not p:
            return
        self._slot_set(slot, "file", p, os.path.basename(p), None)

    def _slot_set(self, slot, kind, src, name, box):
        """the slot's picture: src through the crop box (or the whole picture, cropped or fitted) -> its PNG"""
        dst = os.path.join(appdata("assets", local=True), slot + ".png")
        on = self._on_la()
        crop = self.crop_box.isChecked() if on else self.st.get("crop", True)
        try:
            to_livearea_png(src, slot, dst, crop, box)
        except (ValueError, vpackage.PackageError) as e:
            applog.write("LiveArea %s: %s not usable: %s" % (slot, src, e))
            if on:
                self.la_err.setText(self.t("la.bad", e))
            return False
        applog.write("LiveArea %s: %s %s, box %s" % (slot, kind, name, list(box) if box else None))
        self.assets[slot] = dst
        self.slot_src[slot] = {"kind": kind, "src": src, "name": name, "box": list(box) if box else None}
        self.st["crop"] = crop
        self._save()
        if on:
            self.la_err.setText("")
            self.slot_lbl[slot].setText(self._slot_text(slot))
            self._look_changed()
        return True

    def _slot_crop(self, slot):
        info = self.slot_src.get(slot)
        if not info or not os.path.exists(info.get("src", "")):
            self._slot_pick(slot)
            return
        img = QImage(info["src"])
        if img.isNull():
            self.la_err.setText(self.t("la.bad", os.path.basename(info["src"])))
            return
        d = CropDialog(self, img, vpackage.SIZES[slot], info.get("box"), self.lang, title=self.t("la.crop"))
        if d.exec() and d.result_box:
            self._slot_set(slot, info["kind"], info["src"], info.get("name"), d.result_box)

    def _slot_clear(self, slot):
        self.assets.pop(slot, None)
        self.slot_src.pop(slot, None)
        self._save()
        if self._on_la():
            self.slot_lbl[slot].setText(self._slot_text(slot))
            self._look_changed()

    # pictures from the player's own disc (on by default; the player can turn them off)
    def _art_cache(self):
        return appdata("disc_art", local=True)

    def _read_art(self):
        """start reading the disc's pictures in a worker (once per disc; the cache makes the 2nd time instant)"""
        if self.art_reading:
            return
        if not self.source or not os.path.exists(self.source):
            self._art_say(self.t("la.disc.nosrc"))
            return
        self.art_reading, self.arts_source, self.arts = True, self.source, None
        self.art_partial = []
        self._art_say(self.t("la.disc.reading", 0))
        src, vp = self.source, self.vpack

        def work():
            try:
                arts = disc_art.extract(src, self._art_cache(), vp, on_item=self.bridge.art.emit)
                self.bridge.art_done.emit(arts, None)
            except Exception as e:     # shown, not fatal: the converter's own art stays
                self.bridge.art_done.emit([], str(e))
        self._thread(work)

    def _art_item(self, a):
        self.art_partial.append(a)
        self._art_say(self.t("la.disc.reading", len(self.art_partial)))
        if self.gallery is not None:
            try:
                self.gallery.add_art(a)
            except RuntimeError:
                self.gallery = None

    def _art_done(self, arts, err):
        self.art_reading = False
        self.arts = arts if not err else None
        if self.gallery is not None:
            try:
                self.gallery.finish_reading(self.t("la.disc.err", err) if err else None)
            except RuntimeError:
                self.gallery = None
        if err:
            applog.write("pictures from the disc: not read: %s" % err)
            self._art_say(self.t("la.disc.err", err))
            return
        applog.write("pictures from the disc: %d read" % len(arts))
        if self._art_on() and self.st.get("art_apply"):
            self.st["art_apply"] = False
            for slot, (a, box) in disc_art.suggest(arts, self.vpack).items():
                if slot not in self.assets or (self.slot_src.get(slot) or {}).get("kind") == "disc":
                    self._slot_set(slot, "disc", a.path, a.name, box)
        self._art_say(self.t("la.disc.done", len(arts)))

    def _disc_art_toggled(self, on):
        self.st["disc_art"] = bool(on)
        self._disc_buttons()
        if on:
            self.st["art_apply"] = True
            if self.arts is not None and self.arts_source == self.source:
                self._art_done(self.arts, None)
            else:
                self._read_art()
        else:
            self.st["art_apply"] = False
            for slot in [k for k, v in self.slot_src.items() if v.get("kind") == "disc"]:
                self._slot_clear(slot)
            self._art_say("")
        self._save()

    def _slot_from_disc(self, slot):
        """the gallery opens at once; pictures appear while the disc is read"""
        have = self.arts if self.arts_source == self.source else None
        reading = self.art_reading and self.arts_source == self.source
        self.gallery = GalleryDialog(self, have or (list(self.art_partial) if reading else []), self.lang,
                                     busy=have is None)
        if have is None and not reading:
            self._read_art()
        try:
            ok = self.gallery.exec() and self.gallery.chosen is not None
            a = self.gallery.chosen
        finally:
            self.gallery = None
        if ok:
            box = disc_art.default_box(a.width, a.height, *vpackage.SIZES[slot])
            if self._slot_set(slot, "disc", a.path, a.name, box):
                self._slot_crop(slot)

    def _reset_look(self):
        for s in SLOTS:
            self._slot_clear(s)
        if self.disc_art.isChecked():
            self.disc_art.setChecked(False)
        self.title_edit.setText(self.vpack["app"]["title"])

    def _look_changed(self, *_a):
        title = self.title_edit.text()
        ok = vpackage.title_ok(title)
        self.title_note.setText("" if ok else self.t("la.title.bad"))
        self.st["title"] = title
        self._save()
        if hasattr(self, "next_btn"):
            self.next_btn.setEnabled(ok)
        imgs = {}
        for slot in ("icon0", "bg", "startup"):
            path = self.assets.get(slot)
            if not path:
                path = os.path.join(appdata("assets", local=True), "default_%s.png" % slot)
                if not os.path.exists(path):
                    vpackage.default_art(slot, path)
            imgs[slot] = QImage(path)
        self.preview.set(imgs, title)

    # Settings / Controls
    def _form_items(self, keys=None, skip=()):
        its = vsettings.items(self.pack, self.vpack, self.lang)
        out, grp = [], None
        for it in its:
            if not hasattr(it, "key"):
                grp = it
                continue
            if it.key in skip or (keys is not None and it.key not in keys):
                continue
            out.append((grp, it))
        return out

    def _setting_widget(self, it):
        v = str(self.values.get(it.key, it.default if it.default is not None else ""))
        if it.kind == "bool":
            w = QCheckBox()
            w.setChecked(v == "1")
            w.toggled.connect(lambda on, k=it.key: self._set_value(k, "1" if on else "0"))
        elif it.kind == "range":
            w = QWidget()
            hl = QHBoxLayout(w)
            hl.setContentsMargins(0, 0, 0, 0)
            sl = QSlider(Qt.Horizontal)
            sl.setRange(*it.range)
            sp = QSpinBox()
            sp.setRange(*it.range)
            try:
                sl.setValue(int(v))
                sp.setValue(int(v))
            except ValueError:
                pass
            sl.valueChanged.connect(sp.setValue)
            sp.valueChanged.connect(sl.setValue)
            sp.valueChanged.connect(lambda n, k=it.key: self._set_value(k, str(n)))
            hl.addWidget(sl, 1)
            hl.addWidget(sp)
        elif it.kind == "choice":
            w = QComboBox()
            w.addItems(it.options)
            if v in it.options:
                w.setCurrentText(v)
            w.currentTextChanged.connect(lambda s, k=it.key: self._set_value(k, s))
        else:
            w = QLineEdit(v)
            w.textChanged.connect(lambda s, k=it.key: self._set_value(k, s))
        return w

    def _set_value(self, k, v):
        self.values[k] = v
        self._save()
        if self.page == "controls":
            self.pad.update()
        if hasattr(self, "changed_lbl"):
            self.changed_lbl.setText(self.t("set.changed", self._changed()))

    def _changed(self):
        n = 0
        for _g, it in self._form_items():
            if it.key in self.values and it.default is not None and str(self.values[it.key]) != it.default:
                n += 1
        return n

    def _settings_form(self, items):
        area = QScrollArea()
        area.setWidgetResizable(True)
        inner = QWidget()
        g = QGridLayout(inner)
        row, last = 0, None
        for grp, it in items:
            if grp is not None and grp is not last:
                hl = QLabel("<b>%s</b>" % (getattr(grp, "title_local", None) or grp.title))
                g.addWidget(hl, row, 0, 1, 2)
                row += 1
                last = grp
            g.addWidget(QLabel(it.key), row, 0)
            g.addWidget(self._setting_widget(it), row, 1)
            row += 1
            d = QLabel(" ".join(getattr(it, "comment_local", None) or it.comment))
            d.setWordWrap(True)
            f = d.font()
            f.setPointSizeF(f.pointSizeF() - 0.5)
            d.setFont(f)
            g.addWidget(d, row, 1)
            row += 1
        g.setRowStretch(row, 1)
        area.setWidget(inner)
        return area

    def _page_settings(self):
        st = self.vpack.get("settings", {})
        self._header(3, self.t("set.h"), self.t("set.sub"))
        self.lay.addWidget(self._settings_form(self._form_items(skip=set(st.get("hidden", [])) |
                                                                    set(st.get("controls", [])))), 1)
        row = QHBoxLayout()
        b = QPushButton(self.t("set.reset"))
        b.clicked.connect(self._restore_settings)
        row.addWidget(b)
        self.changed_lbl = QLabel(self.t("set.changed", self._changed()))
        row.addWidget(self.changed_lbl)
        row.addStretch(1)
        self.lay.addLayout(row)
        self._nav("livearea", "controls", stretch=False)

    def _restore_settings(self):
        self.values = {}
        self._save()
        self.show_page(self.page)

    def _ctl_values(self):
        out = {}
        for _g, it in self._form_items(keys=self.vpack["settings"]["controls"]):
            out[it.key] = str(self.values.get(it.key, it.default))
        return out

    def _page_controls(self):
        self._header(4, self.t("ctl.h"), self.t("ctl.sub"))
        self.pad = VitaPad(self._ctl_values)
        self.lay.addWidget(self.pad)
        self.lay.addWidget(self._settings_form(self._form_items(keys=self.vpack["settings"]["controls"])), 1)
        self._nav("settings", "convert", stretch=False)

    # Convert
    def _page_convert(self):
        self._header(5, self.t("conv.h"))
        self.lay.addWidget(QLabel(self.t("conv.summary", self.source, self._folder(), self.st.get("title", ""))))
        more = QGroupBox(self.t("conv.more"))
        ml = QFormLayout(more)
        self.jobs = QSpinBox()
        self.jobs.setRange(1, 64)
        self.jobs.setValue(int(self.st.get("jobs") or os.cpu_count() or 4))
        ml.addRow(self.t("conv.jobs"), self.jobs)
        self.prof = QComboBox()
        self.prof.addItems(list(self.vpack["profile"]))
        self.prof.setCurrentText(self.st.get("profile", "vita-release"))
        ml.addRow(self.t("conv.profile"), self.prof)
        self.priv = QLineEdit(self.st.get("private", ""))
        self.priv_lbl = QLabel(self.t("conv.private"))
        ml.addRow(self.priv_lbl, self.priv)
        self.prof.currentTextChanged.connect(self._prof_changed)
        self._prof_changed(self.prof.currentText())
        self.lay.addWidget(more)
        row = QHBoxLayout()
        self.stop = QPushButton(self.t("conv.stop"))
        self.stop.setEnabled(False)
        self.stop.clicked.connect(self._stop)
        row.addWidget(self.stop)
        self.open_btn = QPushButton(self.t("conv.open"))
        self.open_btn.setEnabled(False)
        self.open_btn.clicked.connect(lambda: os.startfile(self._folder()) if os.name == "nt" else None)
        row.addWidget(self.open_btn)
        row.addStretch(1)
        self.lay.addLayout(row)
        self.step_lbl = QLabel("")
        self.lay.addWidget(self.step_lbl)
        self.bar_all = QProgressBar()
        self.bar_all.setRange(0, len(vpipe.STEPS))
        self.lay.addWidget(self.bar_all)
        self.bar_step = QProgressBar()
        self.lay.addWidget(self.bar_step)
        self.left_lbl = QLabel("")
        self.lay.addWidget(self.left_lbl)
        self.status = QLabel("")
        self.status.setWordWrap(True)
        self.lay.addWidget(self.status)
        lr = QHBoxLayout()
        lr.addWidget(QLabel(self.t("conv.log")))
        lr.addStretch(1)
        lb = QPushButton(self.t("conv.openlog"))
        lb.setToolTip(applog.path())
        lb.clicked.connect(self._open_log)
        lr.addWidget(lb)
        self.lay.addLayout(lr)
        self.log = QPlainTextEdit()
        self.log.setReadOnly(True)
        self.lay.addWidget(self.log, 1)
        self._nav("controls", None, stretch=False, go=(self.t("conv.start"), self._start))

    def _prof_changed(self, name):
        need = bool(self.vpack["profile"].get(name, {}).get("private"))   # developer profiles only (never in a release)
        self.priv.setVisible(need)
        self.priv_lbl.setVisible(need)

    def _start(self):
        if self.running:
            return
        self.st.update(jobs=self.jobs.value(), profile=self.prof.currentText(), private=self.priv.text().strip())
        self._save()
        assets = {k: v for k, v in self.assets.items() if k in SLOTS}
        o = vpipe.Options(self.source, self.st["out"], vprofile=self.prof.currentText(),
                          private=self.priv.text().strip() or None, title=self.st.get("title") or None,
                          livearea=assets, settings=dict(self.values), lang=self.lang, jobs=self.jobs.value(),
                          work=os.path.join(self.st["out"], "_ps2rc_vita_work"))
        self.progress = Progress()
        self.progress.listeners.append(lambda ev: self.bridge.event.emit(ev))
        self.progress.listeners.append(applog.event)
        applog.write("conversion: %s -> %s, profile %s, LiveArea %s, title %r" % (
            self.source, self.st["out"], self.prof.currentText(),
            {k: (self.slot_src.get(k) or {}).get("kind", "file") for k in assets}, self.st.get("title")))
        self.t0 = time.time()
        self.running = True
        self.go.setEnabled(False)
        self.stop.setEnabled(True)
        self.status.setText("")
        ftp = (self.st.get("ftp_ip"), self.st.get("ftp_port", 1337)) if self.st.get("ftp_on") else None

        def work():
            try:
                conv = vpipe.VitaConversion(o, self.progress)
                res = conv.run()
                if ftp and res.get("vpk"):
                    from ps2rc_vita import ftp_install
                    res["install"] = ftp_install.install(ftp[0], ftp[1], conv.data_dir,
                                                         conv.data_root, res["vpk"],
                                                         conv.vpack["app"]["title_id"],
                                                         os.path.join(conv.work, "install"), self.progress,
                                                         log=self.progress.log)
                self.bridge.finished.emit(res, None)
            except ConvertError as e:
                applog.error("conversion failed: %s" % "\n".join(e.lines()))
                self.bridge.finished.emit(None, i18n.error_text(e.code, e.message, e.hint, self.lang))
            except Exception as e:                       # FTP / unexpected: plain text, the log has details
                applog.error("conversion failed", e)
                self.bridge.finished.emit(None, "%s: %s" % (type(e).__name__, e))
            finally:
                self.progress.close()
        self._thread(work)

    def _stop(self):
        if self.running:
            self.progress.cancelled = True

    def _on_event(self, ev):
        if ev[0] == "upd":
            QMessageBox.information(self, self.t("menu.update"), ev[1])
            return
        if self.page != "convert":
            return
        k = ev[0]
        if k == "step":
            self.bar_all.setValue(ev[1] - 1)
            self.step_lbl.setText("%d / %d  %s" % (ev[1], ev[2], i18n.step_title(ev[3], ev[4], self.lang)))
            self.bar_step.setRange(0, 0)
        elif k == "done":
            self.bar_step.setRange(0, 1)
            self.bar_step.setValue(1)
        elif k == "pct":
            _n, done, total = ev[1], ev[2], ev[3]
            if total:
                self.bar_step.setRange(0, 1000)
                self.bar_step.setValue(int(1000 * done / total))
        elif k in ("log", "info", "warn"):
            line = ev[1]
            self.log.appendPlainText(("WARNING: " if k == "warn" else "") + line)
        self.left_lbl.setText(human_secs(time.time() - self.t0))

    def _on_finished(self, res, err):
        self.running = False
        if self.page != "convert":
            return
        self.go.setEnabled(True)
        self.stop.setEnabled(False)
        if err:
            self.status.setText("%s\n%s\n%s" % (self.t("conv.failed"), err, self.t("conv.logfile", applog.path())))
            return
        applog.write("conversion done in %s" % human_secs(res.get("seconds", time.time() - self.t0)))
        self.bar_all.setValue(len(vpipe.STEPS))
        self.open_btn.setEnabled(True)
        secs = human_secs(res.get("seconds", time.time() - self.t0))
        self.status.setText(self.t("conv.done.ftp" if res.get("install") else "conv.done", secs))

    # Check a converted folder
    def _page_check(self):
        h = QLabel(self.t("chk.h"))
        f = h.font()
        f.setBold(True)
        h.setFont(f)
        self.lay.addWidget(h)
        b = QPushButton(self.t("chk.pick"))
        b.clicked.connect(self._check_folder)
        self.lay.addWidget(b, 0, Qt.AlignLeft)
        self.chk_res = QLabel("")
        self.chk_res.setWordWrap(True)
        self.lay.addWidget(self.chk_res)
        self.lay.addStretch(1)
        nav = QHBoxLayout()
        hb = QPushButton(self.t("home"))
        hb.clicked.connect(lambda: self.show_page("home"))
        nav.addWidget(hb)
        nav.addStretch(1)
        self.lay.addLayout(nav)

    def _check_folder(self):
        d = QFileDialog.getExistingDirectory(self, self.t("chk.pick"), self.st.get("out", ""))
        if not d:
            return
        man = os.path.join(d, "MANIFEST.md5")
        if not os.path.exists(man):
            self.chk_res.setText(self.t("chk.bad", 1, 1, "MANIFEST.md5"))
            return

        def work():
            import hashlib
            bad, n = [], 0
            for ln in open(man, encoding="utf-8"):
                if "  " not in ln:
                    continue
                md5, rel = ln.rstrip("\n").split("  ", 1)
                n += 1
                p = os.path.join(d, rel)
                h = hashlib.md5()
                try:
                    with open(p, "rb") as f:
                        for blk in iter(lambda: f.read(1 << 20), b""):
                            h.update(blk)
                except OSError:
                    bad.append(rel)
                    continue
                if h.hexdigest() != md5:
                    bad.append(rel)
            text = self.t("chk.ok", n) if not bad else self.t("chk.bad", len(bad), n, ", ".join(bad[:5]))
            self.bridge.event.emit(("chk", text))
        self.bridge.event.connect(lambda ev: self.chk_res.setText(ev[1]) if ev[0] == "chk" and
                                  self.page == "check" else None)
        self._thread(work)


def _log_uncaught():
    def hook(t, v, tb):
        applog.error("uncaught", v if v is not None else t())
        sys.__excepthook__(t, v, tb)

    def thook(a):
        applog.error("uncaught in a thread", a.exc_value)
    sys.excepthook = hook
    threading.excepthook = thook


def main(argv=None):
    applog.start("window")
    _log_uncaught()
    app = QApplication(sys.argv if argv is None else argv)
    app.setStyle("Fusion")
    qt_wheel.install(app)
    try:
        import app_icon
        app.setWindowIcon(app_icon.qicon())
    except Exception:
        pass
    w = App()
    w.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
