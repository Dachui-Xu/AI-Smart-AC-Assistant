"""
Main PySide6 window for AI Smart AC Assistant Studio.

Layout:
  - Top Toolbar: Serial port auto-discovery, connect/disconnect, demo captures, theme toggle
  - Left Scrollable Command Deck:
      * Live Device Status & System Actions (status / reboot)
      * AC Control Pad + Quick Presets + Protocol Switcher
      * IR Learning Toggle & 4 NVS Raw Slots (Save / Replay)
      * Wi-Fi / MQTT Provisioning & LCD Brightness
  - Right Vertical Splitter:
      * Top: Analysis TabWidget
          1. Interactive IR Oscilloscope (zoom/pan/hover/38kHz carrier/RX inverted)
          2. Protocol Decoder & 8-Byte Bit-Field Table (bidirectional click sync)
          3. Two-Frame Bit & Pulse Diff Comparator
          4. Capture History & Export (JSON / C Array / Import Raw Text)
      * Bottom: Live Color-Coded Serial Console + Manual Command Input
"""

from __future__ import annotations

from datetime import datetime
from typing import List, Optional

from PySide6.QtCore import Qt, QTimer
from PySide6.QtGui import QColor, QTextCursor
from PySide6.QtWidgets import (
    QApplication,
    QCheckBox,
    QComboBox,
    QFileDialog,
    QFormLayout,
    QGridLayout,
    QGroupBox,
    QHBoxLayout,
    QHeaderView,
    QInputDialog,
    QLabel,
    QLineEdit,
    QMainWindow,
    QMessageBox,
    QPlainTextEdit,
    QPushButton,
    QScrollArea,
    QSlider,
    QSpinBox,
    QSplitter,
    QTabWidget,
    QTableWidget,
    QTableWidgetItem,
    QVBoxLayout,
    QWidget,
)

from . import __version__
from .ir_analyzer import (
    GREE_BYTE_DESC,
    CaptureRecord,
    PulseAnnotation,
    analyze_waveform,
    diff_captures,
    encode_gree_demo_pulses,
    encode_nec_demo_pulses,
    export_capture_c_array,
    export_capture_json,
)
from .serial_parser import DeviceStatus, SerialStreamParser
from .serial_worker import SerialPortItem, SerialWorker, discover_serial_ports
from .styles import DARK_QSS, LIGHT_QSS
from .waveform_widget import WaveformOscilloscopeWidget


def _quote_cli_arg(value: str) -> str:
    """Wrap CLI arguments containing whitespace in double quotes for esp_console."""
    if not value:
        return "-"
    if any(ch.isspace() for ch in value):
        escaped = value.replace("\\", "\\\\").replace('"', '\\"')
        return f'"{escaped}"'
    return value


class MainWindow(QMainWindow):
    """Primary desktop window for controlling and analyzing the ESP32-S3 AC controller."""

    def __init__(self) -> None:
        super().__init__()
        self.setWindowTitle(f"AI Smart AC Assistant Studio v{__version__}")
        self.resize(1360, 860)
        self.setMinimumSize(1040, 680)

        self._worker: Optional[SerialWorker] = None
        self._ports: List[SerialPortItem] = []
        self._captures: List[CaptureRecord] = []
        self._current_capture: Optional[CaptureRecord] = None
        self._ir_rx_active = False
        self._dark_theme = True
        self._next_capture_id = 1
        self._worker_cap_map: dict[int, CaptureRecord] = {}

        self._build_ui()
        self._apply_theme(True)
        self._refresh_ports()
        self._set_controls_connected(False)

    # ------------------------------------------------------------------
    # UI Construction
    # ------------------------------------------------------------------
    def _build_ui(self) -> None:
        root = QWidget()
        self.setCentralWidget(root)
        root_layout = QVBoxLayout(root)
        root_layout.setContentsMargins(10, 8, 10, 8)
        root_layout.setSpacing(8)

        root_layout.addWidget(self._build_top_bar())

        main_split = QSplitter(Qt.Orientation.Horizontal)
        main_split.setChildrenCollapsible(False)

        left_scroll = QScrollArea()
        left_scroll.setWidgetResizable(True)
        left_scroll.setMinimumWidth(370)
        left_scroll.setMaximumWidth(450)
        left_scroll.setWidget(self._build_command_deck())

        right_split = QSplitter(Qt.Orientation.Vertical)
        right_split.setChildrenCollapsible(False)
        right_split.addWidget(self._build_analysis_tabs())
        right_split.addWidget(self._build_console_panel())
        right_split.setStretchFactor(0, 3)
        right_split.setStretchFactor(1, 1)

        main_split.addWidget(left_scroll)
        main_split.addWidget(right_split)
        main_split.setStretchFactor(0, 0)
        main_split.setStretchFactor(1, 1)

        root_layout.addWidget(main_split, 1)
        self.statusBar().showMessage("就绪 — 请选择 ESP32-S3 串口连接，或点击「加载演示波形」直接体验分析功能")

    def _build_top_bar(self) -> QWidget:
        bar = QWidget()
        lay = QHBoxLayout(bar)
        lay.setContentsMargins(0, 0, 0, 0)
        lay.setSpacing(8)

        lay.addWidget(QLabel("串口:"))
        self.cmb_port = QComboBox()
        self.cmb_port.setMinimumWidth(260)
        lay.addWidget(self.cmb_port, 1)

        self.btn_refresh_ports = QPushButton("刷新串口")
        self.btn_refresh_ports.clicked.connect(self._refresh_ports)
        lay.addWidget(self.btn_refresh_ports)

        lay.addWidget(QLabel("波特率:"))
        self.cmb_baud = QComboBox()
        self.cmb_baud.addItems(["115200", "230400", "460800", "921600"])
        lay.addWidget(self.cmb_baud)

        self.btn_connect = QPushButton("连接串口")
        self.btn_connect.setProperty("accent", "primary")
        self.btn_connect.clicked.connect(self._toggle_connection)
        lay.addWidget(self.btn_connect)

        self.lbl_conn_badge = QLabel("未连接")
        self.lbl_conn_badge.setStyleSheet("padding: 3px 8px; border-radius: 5px; font-weight: 600;")
        lay.addWidget(self.lbl_conn_badge)

        lay.addStretch(1)

        self.btn_demo = QPushButton("加载演示波形")
        self.btn_demo.setToolTip("无需连接硬件，加载格力 YAW1F 26°C/25°C 与 NEC 演示帧")
        self.btn_demo.clicked.connect(self._load_demo_captures)
        lay.addWidget(self.btn_demo)

        self.btn_import_log = QPushButton("粘贴抓包日志")
        self.btn_import_log.setToolTip("直接粘贴串口捕获的 [IR RX] Captured 文本进行波形可视化")
        self.btn_import_log.clicked.connect(self._import_capture_from_text)
        lay.addWidget(self.btn_import_log)

        self.btn_theme = QPushButton("切换浅色")
        self.btn_theme.clicked.connect(self._toggle_theme)
        lay.addWidget(self.btn_theme)

        return bar

    def _build_command_deck(self) -> QWidget:
        panel = QWidget()
        lay = QVBoxLayout(panel)
        lay.setContentsMargins(2, 2, 6, 8)
        lay.setSpacing(10)

        # 1. Device Status & System Actions
        grp_sys = QGroupBox("1. 设备状态与系统控制")
        sys_lay = QVBoxLayout(grp_sys)
        grid_st = QGridLayout()
        grid_st.setHorizontalSpacing(10)
        grid_st.setVerticalSpacing(4)

        self.lbl_st_proto = QLabel("-")
        self.lbl_st_wifi = QLabel("-")
        self.lbl_st_mqtt = QLabel("-")
        self.lbl_st_target = QLabel("-")
        self.lbl_st_heap = QLabel("-")

        rows = [
            ("当前协议:", self.lbl_st_proto),
            ("Wi-Fi:", self.lbl_st_wifi),
            ("MQTT:", self.lbl_st_mqtt),
            ("目标状态:", self.lbl_st_target),
            ("内存/运行:", self.lbl_st_heap),
        ]
        for r_idx, (title, widget) in enumerate(rows):
            lbl_k = QLabel(title)
            lbl_k.setStyleSheet("color: #8b949e;")
            widget.setWordWrap(True)
            grid_st.addWidget(lbl_k, r_idx, 0)
            grid_st.addWidget(widget, r_idx, 1)
        grid_st.setColumnStretch(1, 1)
        sys_lay.addLayout(grid_st)

        row_sys_btn = QHBoxLayout()
        self.btn_status = QPushButton("刷新状态 (status)")
        self.btn_status.clicked.connect(lambda: self._send_cmd("status"))
        self.btn_reboot = QPushButton("重启设备 (reboot)")
        self.btn_reboot.setProperty("accent", "danger")
        self.btn_reboot.clicked.connect(self._confirm_reboot)
        row_sys_btn.addWidget(self.btn_status)
        row_sys_btn.addWidget(self.btn_reboot)
        sys_lay.addLayout(row_sys_btn)
        lay.addWidget(grp_sys)

        # 2. AC Control & Protocol Selection
        grp_ac = QGroupBox("2. 空调控制与协议切换 (ac)")
        ac_lay = QVBoxLayout(grp_ac)

        # Quick Presets
        row_quick = QHBoxLayout()
        self.btn_q_cool = QPushButton("制冷 26°C")
        self.btn_q_cool.setProperty("accent", "primary")
        self.btn_q_cool.clicked.connect(lambda: self._send_cmd("ac set on cool 26 auto"))
        self.btn_q_heat = QPushButton("制热 28°C")
        self.btn_q_heat.clicked.connect(lambda: self._send_cmd("ac set on heat 28 auto"))
        self.btn_q_off = QPushButton("一键关机")
        self.btn_q_off.setProperty("accent", "danger")
        self.btn_q_off.clicked.connect(lambda: self._send_cmd("ac set off"))
        row_quick.addWidget(self.btn_q_cool)
        row_quick.addWidget(self.btn_q_heat)
        row_quick.addWidget(self.btn_q_off)
        ac_lay.addLayout(row_quick)

        form_ac = QFormLayout()
        form_ac.setSpacing(6)
        self.cmb_ac_power = QComboBox()
        self.cmb_ac_power.addItems(["on", "off"])
        self.cmb_ac_mode = QComboBox()
        self.cmb_ac_mode.addItems(["cool", "heat", "dry", "fan", "auto"])

        temp_row = QHBoxLayout()
        self.sld_ac_temp = QSlider(Qt.Orientation.Horizontal)
        self.sld_ac_temp.setRange(16, 30)
        self.sld_ac_temp.setValue(26)
        self.spn_ac_temp = QSpinBox()
        self.spn_ac_temp.setRange(16, 30)
        self.spn_ac_temp.setValue(26)
        self.spn_ac_temp.setSuffix(" °C")
        self.sld_ac_temp.valueChanged.connect(self.spn_ac_temp.setValue)
        self.spn_ac_temp.valueChanged.connect(self.sld_ac_temp.setValue)
        temp_row.addWidget(self.sld_ac_temp, 1)
        temp_row.addWidget(self.spn_ac_temp)

        self.cmb_ac_fan = QComboBox()
        self.cmb_ac_fan.addItems(["auto", "low", "medium", "high"])
        self.cmb_ac_swing = QComboBox()
        self.cmb_ac_swing.addItems(["off", "auto", "up", "mid_up", "middle", "mid_down", "down"])

        form_ac.addRow("电源:", self.cmb_ac_power)
        form_ac.addRow("模式:", self.cmb_ac_mode)
        form_ac.addRow("温度:", temp_row)
        form_ac.addRow("风速:", self.cmb_ac_fan)
        form_ac.addRow("上下扫风:", self.cmb_ac_swing)
        ac_lay.addLayout(form_ac)

        self.btn_ac_send = QPushButton("发射组合指令 (ac set)")
        self.btn_ac_send.setProperty("accent", "success")
        self.btn_ac_send.clicked.connect(self._send_ac_set)
        ac_lay.addWidget(self.btn_ac_send)

        row_proto = QHBoxLayout()
        self.btn_proto_yaw1f = QPushButton("切协议: gree_yaw1f")
        self.btn_proto_yaw1f.clicked.connect(lambda: self._send_cmd("ac protocol gree_yaw1f"))
        self.btn_proto_ybofb = QPushButton("切协议: gree_ybofb")
        self.btn_proto_ybofb.clicked.connect(lambda: self._send_cmd("ac protocol gree_ybofb"))
        row_proto.addWidget(self.btn_proto_yaw1f)
        row_proto.addWidget(self.btn_proto_ybofb)
        ac_lay.addLayout(row_proto)
        lay.addWidget(grp_ac)

        # 3. IR Capture & Raw Learning Slots
        grp_ir = QGroupBox("3. 红外抓包与原始学习槽 (ir_rx / ir_raw)")
        ir_lay = QVBoxLayout(grp_ir)

        row_rx = QHBoxLayout()
        self.btn_ir_start = QPushButton("开启红外抓包 (ir_rx start)")
        self.btn_ir_start.setProperty("accent", "primary")
        self.btn_ir_start.clicked.connect(self._start_ir_rx)
        self.btn_ir_stop = QPushButton("停止抓包 (ir_rx stop)")
        self.btn_ir_stop.clicked.connect(self._stop_ir_rx)
        row_rx.addWidget(self.btn_ir_start)
        row_rx.addWidget(self.btn_ir_stop)
        ir_lay.addLayout(row_rx)

        self.slot_buttons: List[QPushButton] = []
        default_labels = ["槽0 (如开机)", "槽1 (如关机)", "槽2 (自定义)", "槽3 (自定义)"]
        for slot in range(4):
            row_s = QHBoxLayout()
            edt = QLineEdit(default_labels[slot])
            edt.setMinimumWidth(90)
            btn_save = QPushButton(f"存入槽{slot}")
            btn_save.clicked.connect(lambda _=False, s=slot: self._send_cmd(f"ir_raw save {s}"))
            btn_send = QPushButton(f"回放槽{slot}")
            btn_send.clicked.connect(lambda _=False, s=slot: self._send_cmd(f"ir_raw send {s}"))
            self.slot_buttons.extend([btn_save, btn_send])
            row_s.addWidget(edt, 1)
            row_s.addWidget(btn_save)
            row_s.addWidget(btn_send)
            ir_lay.addLayout(row_s)
        lay.addWidget(grp_ir)

        # 4. Wi-Fi, MQTT & LCD Backlight
        grp_net = QGroupBox("4. 配网、MQTT 与屏幕背光")
        net_lay = QVBoxLayout(grp_net)

        form_wifi = QFormLayout()
        self.edt_wifi_ssid = QLineEdit()
        self.edt_wifi_ssid.setPlaceholderText("Wi-Fi 名称 (SSID)")
        self.edt_wifi_pass = QLineEdit()
        self.edt_wifi_pass.setEchoMode(QLineEdit.EchoMode.Password)
        self.edt_wifi_pass.setPlaceholderText("Wi-Fi 密码")
        form_wifi.addRow("Wi-Fi:", self.edt_wifi_ssid)
        form_wifi.addRow("密码:", self.edt_wifi_pass)
        net_lay.addLayout(form_wifi)

        row_wifi_btn = QHBoxLayout()
        self.btn_wifi_set = QPushButton("保存 Wi-Fi")
        self.btn_wifi_set.clicked.connect(self._send_wifi_set)
        self.btn_wifi_clear = QPushButton("清除 Wi-Fi")
        self.btn_wifi_clear.clicked.connect(lambda: self._send_cmd("wifi clear"))
        row_wifi_btn.addWidget(self.btn_wifi_set)
        row_wifi_btn.addWidget(self.btn_wifi_clear)
        net_lay.addLayout(row_wifi_btn)

        form_mqtt = QFormLayout()
        self.edt_mqtt_uri = QLineEdit()
        self.edt_mqtt_uri.setPlaceholderText("mqtt://192.168.1.10:1883")
        self.edt_mqtt_user = QLineEdit()
        self.edt_mqtt_user.setPlaceholderText("可选，留空代表匿名")
        self.edt_mqtt_pass = QLineEdit()
        self.edt_mqtt_pass.setEchoMode(QLineEdit.EchoMode.Password)
        self.edt_mqtt_pass.setPlaceholderText("可选，留空代表匿名")
        self.edt_mqtt_prefix = QLineEdit("home/ac")
        form_mqtt.addRow("Broker:", self.edt_mqtt_uri)
        form_mqtt.addRow("用户名:", self.edt_mqtt_user)
        form_mqtt.addRow("密码:", self.edt_mqtt_pass)
        form_mqtt.addRow("前缀:", self.edt_mqtt_prefix)
        net_lay.addLayout(form_mqtt)

        row_mqtt_btn = QHBoxLayout()
        self.btn_mqtt_set = QPushButton("保存 MQTT")
        self.btn_mqtt_set.clicked.connect(self._send_mqtt_set)
        self.btn_mqtt_clear = QPushButton("清除 MQTT")
        self.btn_mqtt_clear.clicked.connect(lambda: self._send_cmd("mqtt clear"))
        row_mqtt_btn.addWidget(self.btn_mqtt_set)
        row_mqtt_btn.addWidget(self.btn_mqtt_clear)
        net_lay.addLayout(row_mqtt_btn)

        row_lcd = QHBoxLayout()
        row_lcd.addWidget(QLabel("背光:"))
        self.sld_lcd = QSlider(Qt.Orientation.Horizontal)
        self.sld_lcd.setRange(0, 100)
        self.sld_lcd.setValue(80)
        self.lbl_lcd_val = QLabel("80%")
        self.lbl_lcd_val.setMinimumWidth(36)
        self.sld_lcd.valueChanged.connect(lambda v: self.lbl_lcd_val.setText(f"{v}%"))
        self.btn_lcd_apply = QPushButton("应用亮度")
        self.btn_lcd_apply.clicked.connect(lambda: self._send_cmd(f"lcd brightness {self.sld_lcd.value()}"))
        row_lcd.addWidget(self.sld_lcd, 1)
        row_lcd.addWidget(self.lbl_lcd_val)
        row_lcd.addWidget(self.btn_lcd_apply)
        net_lay.addLayout(row_lcd)

        lay.addWidget(grp_net)
        lay.addStretch(1)
        return panel

    def _build_analysis_tabs(self) -> QTabWidget:
        self.tabs = QTabWidget()

        # --- Tab 1: Interactive Oscilloscope ---
        tab_scope = QWidget()
        scope_lay = QVBoxLayout(tab_scope)
        scope_lay.setSpacing(6)

        ctrl_row = QHBoxLayout()
        self.lbl_cap_summary = QLabel("未选择波形")
        self.lbl_cap_summary.setStyleSheet("font-weight: 600;")
        ctrl_row.addWidget(self.lbl_cap_summary, 1)

        self.chk_carrier = QCheckBox("38 kHz 载波")
        self.chk_carrier.setChecked(True)
        self.chk_carrier.toggled.connect(lambda v: self.oscilloscope.set_show_carrier(v))
        ctrl_row.addWidget(self.chk_carrier)

        self.chk_rx_inv = QCheckBox("GPIO5 反向包络")
        self.chk_rx_inv.setChecked(True)
        self.chk_rx_inv.toggled.connect(lambda v: self.oscilloscope.set_show_rx_inverted(v))
        ctrl_row.addWidget(self.chk_rx_inv)

        btn_zin = QPushButton("放大 +")
        btn_zin.clicked.connect(lambda: self.oscilloscope.zoom_by(0.6))
        btn_zout = QPushButton("缩小 -")
        btn_zout.clicked.connect(lambda: self.oscilloscope.zoom_by(1.6))
        btn_zrst = QPushButton("全景 1:1")
        btn_zrst.clicked.connect(lambda: self.oscilloscope.reset_zoom())
        ctrl_row.addWidget(btn_zin)
        ctrl_row.addWidget(btn_zout)
        ctrl_row.addWidget(btn_zrst)
        scope_lay.addLayout(ctrl_row)

        self.oscilloscope = WaveformOscilloscopeWidget()
        self.oscilloscope.pulse_selected.connect(self._on_pulse_selected)
        scope_lay.addWidget(self.oscilloscope, 1)

        # Quick timing stats strip
        self.lbl_timing_strip = QLabel("脉宽统计: 引导头 --/-- µs  |  平均 Mark -- µs  |  Logic 0 Space -- µs  |  Logic 1 Space -- µs")
        self.lbl_timing_strip.setStyleSheet("color: #8b949e; font-size: 12px;")
        scope_lay.addWidget(self.lbl_timing_strip)

        self.tabs.addTab(tab_scope, "1. 示波器波形")

        # --- Tab 2: Protocol Decoder & Byte Table ---
        tab_dec = QWidget()
        dec_lay = QVBoxLayout(tab_dec)

        dec_top = QHBoxLayout()
        self.lbl_dec_banner = QLabel("捕获或加载波形后，这里自动显示协议家族、空调参数及逐字节位域解析。")
        self.lbl_dec_banner.setWordWrap(True)
        dec_top.addWidget(self.lbl_dec_banner, 1)

        self.btn_apply_detected_proto = QPushButton("一键应用识别协议到设备")
        self.btn_apply_detected_proto.setProperty("accent", "success")
        self.btn_apply_detected_proto.setEnabled(False)
        self.btn_apply_detected_proto.clicked.connect(self._apply_detected_protocol)
        dec_top.addWidget(self.btn_apply_detected_proto)
        dec_lay.addLayout(dec_top)

        self.tbl_bytes = QTableWidget(0, 5)
        self.tbl_bytes.setHorizontalHeaderLabels(["字节", "Hex", "Binary (b7..b0)", "关键字段 / 含义", "脉冲范围"])
        self.tbl_bytes.horizontalHeader().setSectionResizeMode(3, QHeaderView.ResizeMode.Stretch)
        self.tbl_bytes.setEditTriggers(QTableWidget.EditTrigger.NoEditTriggers)
        self.tbl_bytes.setSelectionBehavior(QTableWidget.SelectionBehavior.SelectRows)
        self.tbl_bytes.setAlternatingRowColors(True)
        self.tbl_bytes.cellClicked.connect(self._on_byte_row_clicked)
        dec_lay.addWidget(self.tbl_bytes, 1)

        self.txt_dec_details = QPlainTextEdit()
        self.txt_dec_details.setReadOnly(True)
        self.txt_dec_details.setMaximumHeight(110)
        dec_lay.addWidget(self.txt_dec_details)

        self.tabs.addTab(tab_dec, "2. 协议解码与位域")

        # --- Tab 3: Two-Frame Bit & Pulse Diff ---
        tab_diff = QWidget()
        diff_lay = QVBoxLayout(tab_diff)

        diff_bar = QHBoxLayout()
        diff_bar.addWidget(QLabel("基准帧 A:"))
        self.cmb_diff_a = QComboBox()
        diff_bar.addWidget(self.cmb_diff_a, 1)
        diff_bar.addWidget(QLabel("对比帧 B:"))
        self.cmb_diff_b = QComboBox()
        diff_bar.addWidget(self.cmb_diff_b, 1)
        btn_run_diff = QPushButton("开始逐位对比 (Diff)")
        btn_run_diff.setProperty("accent", "primary")
        btn_run_diff.clicked.connect(self._run_capture_diff)
        btn_clear_diff = QPushButton("清除示波器高亮")
        btn_clear_diff.clicked.connect(lambda: self.oscilloscope.set_diff_indices(set()))
        diff_bar.addWidget(btn_run_diff)
        diff_bar.addWidget(btn_clear_diff)
        diff_lay.addLayout(diff_bar)

        self.txt_diff_report = QPlainTextEdit()
        self.txt_diff_report.setReadOnly(True)
        self.txt_diff_report.setPlaceholderText("至少捕获或加载 2 个波形（如 26°C vs 25°C）后点击「开始逐位对比」，差异字节、XOR 位掩码及脉冲索引会在这里列出并在示波器上标红。")
        diff_lay.addWidget(self.txt_diff_report, 1)

        self.tabs.addTab(tab_diff, "3. 双帧对比 (Diff)")

        # --- Tab 4: History & Export ---
        tab_hist = QWidget()
        hist_lay = QVBoxLayout(tab_hist)

        hist_bar = QHBoxLayout()
        btn_exp_json = QPushButton("导出 JSON")
        btn_exp_json.clicked.connect(self._export_current_json)
        btn_exp_c = QPushButton("导出 C 脉冲数组")
        btn_exp_c.clicked.connect(self._export_current_c)
        btn_copy_c = QPushButton("复制 C 数组到剪贴板")
        btn_copy_c.clicked.connect(self._copy_current_c)
        btn_clear_hist = QPushButton("清空历史")
        btn_clear_hist.clicked.connect(self._clear_history)
        hist_bar.addWidget(btn_exp_json)
        hist_bar.addWidget(btn_exp_c)
        hist_bar.addWidget(btn_copy_c)
        hist_bar.addStretch(1)
        hist_bar.addWidget(btn_clear_hist)
        hist_lay.addLayout(hist_bar)

        self.tbl_history = QTableWidget(0, 5)
        self.tbl_history.setHorizontalHeaderLabels(["ID", "时间", "协议识别", "脉冲数 / 时长", "解码摘要"])
        self.tbl_history.horizontalHeader().setSectionResizeMode(4, QHeaderView.ResizeMode.Stretch)
        self.tbl_history.setEditTriggers(QTableWidget.EditTrigger.NoEditTriggers)
        self.tbl_history.setSelectionBehavior(QTableWidget.SelectionBehavior.SelectRows)
        self.tbl_history.setAlternatingRowColors(True)
        self.tbl_history.cellClicked.connect(self._on_history_row_clicked)
        hist_lay.addWidget(self.tbl_history, 1)

        self.tabs.addTab(tab_hist, "4. 历史记录与导出")
        return self.tabs

    def _build_console_panel(self) -> QGroupBox:
        grp = QGroupBox("串口实时终端 (ESP32-S3 USB Serial/JTAG)")
        lay = QVBoxLayout(grp)
        lay.setSpacing(6)

        self.txt_console = QPlainTextEdit()
        self.txt_console.setReadOnly(True)
        self.txt_console.setMaximumBlockCount(1500)
        lay.addWidget(self.txt_console, 1)

        row_in = QHBoxLayout()
        self.edt_manual_cmd = QLineEdit()
        self.edt_manual_cmd.setPlaceholderText("也可在此直接输入任意固件命令（回车发送），例如 help / status / ac set on cool 25")
        self.edt_manual_cmd.returnPressed.connect(self._send_manual_cmd)
        self.btn_manual_send = QPushButton("发送")
        self.btn_manual_send.clicked.connect(self._send_manual_cmd)
        btn_clear_log = QPushButton("清屏")
        btn_clear_log.clicked.connect(self.txt_console.clear)
        btn_save_log = QPushButton("保存日志")
        btn_save_log.clicked.connect(self._save_console_log)
        row_in.addWidget(self.edt_manual_cmd, 1)
        row_in.addWidget(self.btn_manual_send)
        row_in.addWidget(btn_clear_log)
        row_in.addWidget(btn_save_log)
        lay.addLayout(row_in)
        return grp

    # ------------------------------------------------------------------
    # Theme & Connection Management
    # ------------------------------------------------------------------
    def _apply_theme(self, dark: bool) -> None:
        self._dark_theme = dark
        app = QApplication.instance()
        if app is not None:
            app.setStyleSheet(DARK_QSS if dark else LIGHT_QSS)
        self.oscilloscope.set_theme(dark)
        self.btn_theme.setText("切换浅色" if dark else "切换深色")

    def _toggle_theme(self) -> None:
        self._apply_theme(not self._dark_theme)

    def _refresh_ports(self) -> None:
        current_dev = self.cmb_port.currentData()
        self._ports = discover_serial_ports()
        self.cmb_port.clear()
        if not self._ports:
            self.cmb_port.addItem("未检测到串口设备", None)
        else:
            for item in self._ports:
                self.cmb_port.addItem(item.display_text, item.device)
            if current_dev:
                idx = self.cmb_port.findData(current_dev)
                if idx >= 0:
                    self.cmb_port.setCurrentIndex(idx)

    def _set_controls_connected(self, connected: bool) -> None:
        self.cmb_port.setEnabled(not connected)
        self.cmb_baud.setEnabled(not connected)
        self.btn_refresh_ports.setEnabled(not connected)

        if connected:
            self.btn_connect.setText("断开串口")
            self.btn_connect.setProperty("accent", "danger")
            self.lbl_conn_badge.setText("已连接")
            self.lbl_conn_badge.setStyleSheet(
                "background:#238636; color:#ffffff; padding:3px 8px; border-radius:5px; font-weight:600;"
            )
        else:
            self.btn_connect.setText("连接串口")
            self.btn_connect.setProperty("accent", "primary")
            self.lbl_conn_badge.setText("未连接")
            self.lbl_conn_badge.setStyleSheet(
                "background:#484f58; color:#e6edf3; padding:3px 8px; border-radius:5px; font-weight:600;"
            )
            self._ir_rx_active = False

        self.btn_connect.style().unpolish(self.btn_connect)
        self.btn_connect.style().polish(self.btn_connect)

        device_widgets = [
            self.btn_status,
            self.btn_reboot,
            self.btn_q_cool,
            self.btn_q_heat,
            self.btn_q_off,
            self.btn_ac_send,
            self.btn_proto_yaw1f,
            self.btn_proto_ybofb,
            self.btn_ir_start,
            self.btn_ir_stop,
            self.btn_wifi_set,
            self.btn_wifi_clear,
            self.btn_mqtt_set,
            self.btn_mqtt_clear,
            self.btn_lcd_apply,
            self.btn_manual_send,
            *self.slot_buttons,
        ]
        for w in device_widgets:
            w.setEnabled(connected)
        self._update_apply_proto_button()

    def _toggle_connection(self) -> None:
        if self._worker is not None and self._worker.isRunning():
            self._worker.stop()
            self._worker.wait(1500)
            self._worker = None
            return

        port = self.cmb_port.currentData()
        if not port:
            QMessageBox.warning(self, "未选择串口", "请先插入 ESP32-S3 并点击「刷新串口」。")
            return

        baud = int(self.cmb_baud.currentText())
        self._worker_cap_map.clear()
        self._worker = SerialWorker(port, baud, self)
        self._worker.lines_received.connect(self._on_serial_lines)
        self._worker.capture_received.connect(self._on_capture_received)
        self._worker.firmware_note_received.connect(self._on_firmware_note_received)
        self._worker.status_received.connect(self._on_status_received)
        self._worker.tx_logged.connect(self._on_tx_logged)
        self._worker.connected_changed.connect(self._on_connected_changed)
        self._worker.error_occurred.connect(self._on_serial_error)
        self._worker.start()

    def _on_connected_changed(self, connected: bool, port: str) -> None:
        self._set_controls_connected(connected)
        if connected:
            self._append_log(f"[HOST] 已连接 {port} ({self.cmb_baud.currentText()} 8N1)", "#3fb950")
            self.statusBar().showMessage(f"已连接 {port}")
            QTimer.singleShot(350, lambda: self._send_cmd("status"))
        else:
            self._append_log(f"[HOST] 串口 {port} 已断开", "#d29922")
            self.statusBar().showMessage("串口已断开")

    def _on_serial_error(self, msg: str) -> None:
        self._append_log(f"[ERROR] {msg}", "#f85149")
        self.statusBar().showMessage(msg)

    # ------------------------------------------------------------------
    # Command Senders
    # ------------------------------------------------------------------
    def _send_cmd(self, cmd: str) -> None:
        if self._worker is None or not self._worker.isRunning():
            self.statusBar().showMessage("请先连接串口后再发送命令")
            return
        self._worker.send_command(cmd)

    def _send_manual_cmd(self) -> None:
        cmd = self.edt_manual_cmd.text().strip()
        if not cmd:
            return
        self._send_cmd(cmd)
        self.edt_manual_cmd.clear()

    def _send_ac_set(self) -> None:
        pwr = self.cmb_ac_power.currentText()
        if pwr == "off":
            self._send_cmd("ac set off")
            return
        cmd = (
            f"ac set {pwr} {self.cmb_ac_mode.currentText()} "
            f"{self.spn_ac_temp.value()} {self.cmb_ac_fan.currentText()} "
            f"{self.cmb_ac_swing.currentText()}"
        )
        self._send_cmd(cmd)

    def _start_ir_rx(self) -> None:
        self._ir_rx_active = True
        self._send_cmd("ir_rx start")
        self.statusBar().showMessage("红外抓包已开启 — 请将原装遥控器对准 GPIO5 接收头按任意键")

    def _stop_ir_rx(self) -> None:
        self._ir_rx_active = False
        self._send_cmd("ir_rx stop")
        self.statusBar().showMessage("红外抓包已停止")

    def _send_wifi_set(self) -> None:
        ssid = self.edt_wifi_ssid.text().strip()
        if not ssid:
            QMessageBox.warning(self, "参数缺失", "请输入 Wi-Fi SSID。")
            return
        pwd = self.edt_wifi_pass.text()
        if pwd:
            self._send_cmd(f"wifi set {_quote_cli_arg(ssid)} {_quote_cli_arg(pwd)}")
        else:
            self._send_cmd(f"wifi set {_quote_cli_arg(ssid)}")

    def _send_mqtt_set(self) -> None:
        uri = self.edt_mqtt_uri.text().strip()
        if not uri:
            QMessageBox.warning(self, "参数缺失", "请输入 MQTT Broker URI（如 mqtt://192.168.1.10:1883）。")
            return
        user = _quote_cli_arg(self.edt_mqtt_user.text().strip())
        pwd = _quote_cli_arg(self.edt_mqtt_pass.text())
        prefix = _quote_cli_arg(self.edt_mqtt_prefix.text().strip() or "home/ac")
        self._send_cmd(f"mqtt set {_quote_cli_arg(uri)} {user} {pwd} {prefix}")

    def _confirm_reboot(self) -> None:
        reply = QMessageBox.question(self, "确认重启", "确定要重启 ESP32-S3 控制器吗？")
        if reply == QMessageBox.StandardButton.Yes:
            self._send_cmd("reboot")

    # ------------------------------------------------------------------
    # Incoming Data Handlers
    # ------------------------------------------------------------------
    def _on_tx_logged(self, cmd: str) -> None:
        self._append_log(f">>> {cmd}", "#58a6ff")

    def _on_serial_lines(self, lines: List[str]) -> None:
        for line in lines:
            if not line.strip():
                continue
            color = None
            if "[IR RX]" in line:
                color = "#3fb950"
            elif " E (" in line or "Error" in line or "failed" in line.lower():
                color = "#f85149"
            elif " W (" in line:
                color = "#d29922"
            self._append_log(line, color)

    def _append_log(self, text: str, color_hex: Optional[str] = None) -> None:
        cursor = self.txt_console.textCursor()
        cursor.movePosition(QTextCursor.MoveOperation.End)
        if color_hex:
            fmt = cursor.charFormat()
            fmt.setForeground(QColor(color_hex))
            cursor.setCharFormat(fmt)
            cursor.insertText(text + "\n")
            fmt.setForeground(QColor("#c9d1d9" if self._dark_theme else "#1f2328"))
            cursor.setCharFormat(fmt)
        else:
            cursor.insertText(text + "\n")
        self.txt_console.setTextCursor(cursor)
        self.txt_console.ensureCursorVisible()

    def _on_status_received(self, st: DeviceStatus) -> None:
        self.lbl_st_proto.setText(st.protocol_name)
        wifi_txt = f"{'已连 ' + st.wifi_ip if st.wifi_connected else ('未配置' if not st.wifi_configured else '重连中')} ({st.wifi_rssi} dBm)"
        self.lbl_st_wifi.setText(wifi_txt)
        mqtt_txt = "在线" if st.mqtt_connected else ("未配置" if not st.mqtt_configured else "离线")
        self.lbl_st_mqtt.setText(mqtt_txt)
        self.lbl_st_target.setText(
            f"{'ON' if st.power else 'OFF'} | {st.mode} | {st.temperature_c}°C | fan:{st.fan_speed} | swing:{st.swing_v}"
        )
        bat_part = f" | BAT {st.battery_mv / 1000.0:.2f}V" if st.battery_mv >= 1000 else ""
        self.lbl_st_heap.setText(
            f"Free {st.heap_free_b // 1024} KB (PSRAM {st.psram_free_b // 1024} KB) | {st.uptime_s}s{bat_part}"
        )

    def _on_capture_received(self, rec: CaptureRecord) -> None:
        worker_cap_id = rec.capture_id
        rec.capture_id = self._next_capture_id
        self._next_capture_id += 1
        rec.label = f"#{rec.capture_id} {rec.analysis.protocol_family}"
        self._worker_cap_map[worker_cap_id] = rec

        self._captures.append(rec)
        self._add_history_row(rec)
        self._select_capture(rec)
        self.statusBar().showMessage(
            f"捕获新波形 #{rec.capture_id}: {rec.analysis.protocol_family} ({rec.analysis.pulse_count} 对脉冲)"
        )

    def _on_firmware_note_received(self, worker_cap_id: int, note: str) -> None:
        rec = self._worker_cap_map.get(worker_cap_id)
        if rec is None:
            return
        rec.firmware_note = note
        if self._current_capture is rec:
            self._render_decode_tab(rec)

    # ------------------------------------------------------------------
    # Waveform Display, Protocol Decoding & Diff
    # ------------------------------------------------------------------
    def _add_history_row(self, rec: CaptureRecord) -> None:
        row = self.tbl_history.rowCount()
        self.tbl_history.insertRow(row)
        self.tbl_history.setItem(row, 0, QTableWidgetItem(f"#{rec.capture_id}"))
        self.tbl_history.setItem(row, 1, QTableWidgetItem(rec.timestamp))
        self.tbl_history.setItem(row, 2, QTableWidgetItem(rec.analysis.protocol_family))
        self.tbl_history.setItem(
            row, 3, QTableWidgetItem(f"{rec.analysis.pulse_count} 对 / {rec.analysis.total_duration_us / 1000.0:.1f} ms")
        )
        self.tbl_history.setItem(row, 4, QTableWidgetItem(rec.analysis.summary))

        label = f"#{rec.capture_id} [{rec.timestamp}] {rec.analysis.protocol_family}"
        self.cmb_diff_a.addItem(label, rec.capture_id)
        self.cmb_diff_b.addItem(label, rec.capture_id)
        if len(self._captures) >= 2:
            self.cmb_diff_a.setCurrentIndex(len(self._captures) - 2)
            self.cmb_diff_b.setCurrentIndex(len(self._captures) - 1)

    def _select_capture(self, rec: CaptureRecord) -> None:
        self._current_capture = rec
        an = rec.analysis
        self.oscilloscope.set_diff_indices(set())
        self.oscilloscope.set_capture(rec)

        self.lbl_cap_summary.setText(f"当前波形: #{rec.capture_id} · {an.protocol_family}")
        z_txt = f"{an.zero_space_us:.0f} µs" if an.zero_space_us is not None else "--"
        o_txt = f"{an.one_space_us:.0f} µs" if an.one_space_us is not None else "--"
        self.lbl_timing_strip.setText(
            f"引导头: {an.header_mark_us}/{an.header_space_us} µs  |  "
            f"平均 Mark: {an.avg_bit_mark_us:.0f} µs  |  "
            f"Logic 0 Space: {z_txt}  |  Logic 1 Space: {o_txt}  |  "
            f"总长: {an.total_duration_us / 1000.0:.1f} ms ({an.pulse_count} 对)"
        )

        self._render_decode_tab(rec)
        self._update_apply_proto_button()

    def _update_apply_proto_button(self) -> None:
        connected = self._worker is not None and self._worker.isRunning()
        rec_proto = (
            self._current_capture.analysis.recommended_protocol
            if self._current_capture is not None
            else None
        )
        self.btn_apply_detected_proto.setEnabled(bool(connected and rec_proto))
        if rec_proto:
            self.btn_apply_detected_proto.setText(f"一键切换设备协议为 {rec_proto}")
        else:
            self.btn_apply_detected_proto.setText("一键应用识别协议到设备")

    def _apply_detected_protocol(self) -> None:
        if self._current_capture and self._current_capture.analysis.recommended_protocol:
            proto = self._current_capture.analysis.recommended_protocol
            self._send_cmd(f"ac protocol {proto}")

    def _render_decode_tab(self, rec: CaptureRecord) -> None:
        an = rec.analysis
        self.tbl_bytes.setRowCount(0)

        if an.gree is not None:
            g = an.gree
            chk_str = "校验通过" if g.checksum_ok else f"校验失败 (期望 0x{g.checksum_calc:X})"
            self.lbl_dec_banner.setText(
                f"识别结果: {an.protocol_family}  |  {chk_str}\n"
                f"电源={'ON' if g.power else 'OFF'}  模式={g.mode}  温度={g.temperature_c}°C  "
                f"风速={g.fan_speed}  上下扫风={g.swing_v}  左右扫风={'ON' if g.swing_h else 'OFF'}  "
                f"强劲={'ON' if g.turbo else 'OFF'}  睡眠={'ON' if g.sleep else 'OFF'}  "
                f"屏显={'ON' if g.light else 'OFF'}  节能={'ON' if g.econo else 'OFF'}"
            )
            self.tbl_bytes.setRowCount(8)
            for idx in range(8):
                b_val = g.raw_bytes[idx]
                start_p = 1 + idx * 8 if idx < 4 else 37 + (idx - 4) * 8
                end_p = start_p + 7
                name, desc = GREE_BYTE_DESC[idx]
                self.tbl_bytes.setItem(idx, 0, QTableWidgetItem(name))
                self.tbl_bytes.setItem(idx, 1, QTableWidgetItem(f"0x{b_val:02X}"))
                self.tbl_bytes.setItem(idx, 2, QTableWidgetItem(f"{b_val:08b}"))
                self.tbl_bytes.setItem(idx, 3, QTableWidgetItem(desc))
                self.tbl_bytes.setItem(idx, 4, QTableWidgetItem(f"Pulse #{start_p}..#{end_p}"))

            lo_terms = " + ".join(f"0x{g.raw_bytes[i] & 0x0F:X}" for i in range(4))
            hi_terms = " + ".join(f"0x{(g.raw_bytes[i] >> 4) & 0x0F:X}" for i in range(4, 7))
            self.txt_dec_details.setPlainText(
                f"Gree 8-Byte Hex : {' '.join(f'{b:02X}' for b in g.raw_bytes)}\n"
                f"Checksum Formula: (10 + [{lo_terms}] + [{hi_terms}]) & 0xF = 0x{g.checksum_calc:X} "
                f"(Stored: 0x{g.checksum_stored:X} -> {'OK' if g.checksum_ok else 'MISMATCH'})\n"
                f"Firmware Note   : {rec.firmware_note or '(offline/host decoded)'}"
            )
            return

        # Non-Gree generic protocol readout
        self.lbl_dec_banner.setText(f"识别结果: {an.protocol_family}\n{an.summary}")
        if an.generic_bytes_lsb:
            self.tbl_bytes.setRowCount(len(an.generic_bytes_lsb))
            for idx, b_val in enumerate(an.generic_bytes_lsb):
                self.tbl_bytes.setItem(idx, 0, QTableWidgetItem(f"Byte {idx}"))
                self.tbl_bytes.setItem(idx, 1, QTableWidgetItem(f"0x{b_val:02X}"))
                self.tbl_bytes.setItem(idx, 2, QTableWidgetItem(f"{b_val:08b}"))
                self.tbl_bytes.setItem(idx, 3, QTableWidgetItem("Generic LSB-first extracted byte"))
                self.tbl_bytes.setItem(idx, 4, QTableWidgetItem(f"Bits {idx * 8}..{idx * 8 + 7}"))
        self.txt_dec_details.setPlainText(
            f"Extracted Bitstream ({len(an.generic_bits)} bits):\n{an.generic_bits or '(none)'}\n"
            f"LSB Hex Bytes: {' '.join(f'{b:02X}' for b in an.generic_bytes_lsb) or '(none)'}\n"
            f"Tip: 对非格力空调，可使用「双帧对比」抓两次不同温度找出变化位，或直接存入 NVS 槽位 0..3 回放。"
        )

    def _on_byte_row_clicked(self, row: int, _col: int) -> None:
        if not self._current_capture:
            return
        if self._current_capture.analysis.gree is not None and 0 <= row < 8:
            pulse_idx = (1 + row * 8) if row < 4 else (37 + (row - 4) * 8)
            self.oscilloscope.focus_pulse(pulse_idx)

    def _on_pulse_selected(self, ann: Optional[PulseAnnotation]) -> None:
        if ann is None or not self._current_capture:
            return
        if self._current_capture.analysis.gree is not None and ann.label.startswith("B") and "." in ann.label:
            try:
                byte_idx = int(ann.label[1:].split(".")[0])
                self.tbl_bytes.selectRow(byte_idx)
            except ValueError:
                pass

    def _on_history_row_clicked(self, row: int, _col: int) -> None:
        if 0 <= row < len(self._captures):
            self._select_capture(self._captures[row])

    def _run_capture_diff(self) -> None:
        id_a = self.cmb_diff_a.currentData()
        id_b = self.cmb_diff_b.currentData()
        cap_a = next((c for c in self._captures if c.capture_id == id_a), None)
        cap_b = next((c for c in self._captures if c.capture_id == id_b), None)
        if cap_a is None or cap_b is None:
            QMessageBox.information(self, "需要两帧波形", "请先捕获或加载至少 2 个波形后再进行对比。")
            return

        diff = diff_captures(cap_a, cap_b)
        self._select_capture(cap_b)
        self.oscilloscope.set_diff_indices(set(diff.differing_pulse_indices))

        lines = [
            f"=== 双帧对比结果: #{cap_a.capture_id} ({cap_a.analysis.protocol_family}) vs #{cap_b.capture_id} ({cap_b.analysis.protocol_family}) ===",
            f"脉冲总数: A={diff.pulse_count_a}, B={diff.pulse_count_b} | 明显差异脉冲数 (>220 µs): {len(diff.differing_pulse_indices)}",
            "",
        ]
        if diff.field_diffs:
            lines.append("[格力语义字段差异]")
            for k, va, vb in diff.field_diffs:
                lines.append(f"  - {k:12s}: {va}  -->  {vb}")
            lines.append("")

        if diff.differing_bytes:
            lines.append(f"[字节级差异 ({diff.byte_source})]")
            for idx, va, vb, xor_m in diff.differing_bytes:
                changed_bits = [f"b{b}" for b in range(8) if (xor_m >> b) & 1]
                lines.append(
                    f"  - Byte {idx}: 0x{va:02X} ({va:08b})  -->  0x{vb:02X} ({vb:08b})  "
                    f"XOR=0x{xor_m:02X} (变化位: {', '.join(changed_bits)})"
                )
            lines.append("")
        else:
            lines.append("[字节级差异] 无字节差异（两帧解码内容完全一致）。\n")

        if diff.pulse_deltas:
            lines.append("[脉宽显著差异明细 (前 32 项，已在示波器上标红)]")
            for idx, mA, sA, mB, sB in diff.pulse_deltas[:32]:
                lines.append(f"  - Pulse #{idx:3d}: A=({mA:5d}, {sA:5d}) µs   B=({mB:5d}, {sB:5d}) µs")

        self.txt_diff_report.setPlainText("\n".join(lines))

    # ------------------------------------------------------------------
    # Demo, Import, Export & Log Save
    # ------------------------------------------------------------------
    def _load_demo_captures(self) -> None:
        samples = [
            (
                "Gree YAW1F Cool 26C",
                encode_gree_demo_pulses(True, "cool", 26, "auto", model_a=True, jitter_us=30, seed=11),
            ),
            (
                "Gree YAW1F Cool 25C",
                encode_gree_demo_pulses(True, "cool", 25, "high", model_a=True, jitter_us=30, seed=22),
            ),
            (
                "NEC 32-bit Sample",
                encode_nec_demo_pulses(0x04, 0x08, jitter_us=25),
            ),
        ]
        ts = datetime.now().strftime("%H:%M:%S")
        for title, pulses in samples:
            cap_id = self._next_capture_id
            self._next_capture_id += 1
            rec = CaptureRecord(
                capture_id=cap_id,
                timestamp=ts,
                label=title,
                pulses=pulses,
                analysis=analyze_waveform(pulses),
                firmware_note=f"Demo sample: {title}",
            )
            self._captures.append(rec)
            self._add_history_row(rec)
            self._select_capture(rec)

        # Highlight the first Gree sample by default
        self._select_capture(self._captures[-3])
        self._append_log("[HOST] 已加载 3 组演示波形（格力 26°C、格力 25°C 高风、NEC 32-bit），可直接体验缩放/位域/双帧对比。", "#58a6ff")

    def _import_capture_from_text(self) -> None:
        text, ok = QInputDialog.getMultiLineText(
            self,
            "导入串口抓包日志",
            "粘贴包含 `[IR RX] Captured ...` 和 `(mark,space)` 的串口输出：",
        )
        if not ok or not text.strip():
            return
        parser = SerialStreamParser()
        captured: List[CaptureRecord] = []
        by_parser_id: dict[int, CaptureRecord] = {}
        for line in text.splitlines():
            ev = parser.feed_line(line)
            for cap in ev.captures:
                captured.append(cap)
                by_parser_id[cap.capture_id] = cap
            for cap_id, note in ev.firmware_notes:
                target = by_parser_id.get(cap_id)
                if target is not None:
                    target.firmware_note = note
        pending = parser.flush_pending_capture()
        if pending is not None:
            captured.append(pending)

        if not captured:
            QMessageBox.warning(self, "未识别到波形", "未能从粘贴内容中解析出 `[IR RX] Captured ...` 及 `(mark,space)` 数据。")
            return
        for rec in captured:
            rec.capture_id = self._next_capture_id
            self._next_capture_id += 1
            rec.label = f"#{rec.capture_id} {rec.analysis.protocol_family}"
            self._captures.append(rec)
            self._add_history_row(rec)
            self._select_capture(rec)
        self.tabs.setCurrentIndex(0)

    def _export_current_json(self) -> None:
        if not self._current_capture:
            QMessageBox.information(self, "无波形", "请先捕获或选中一个波形。")
            return
        path, _ = QFileDialog.getSaveFileName(
            self, "导出 JSON", f"ir_capture_{self._current_capture.capture_id}.json", "JSON (*.json)"
        )
        if path:
            with open(path, "w", encoding="utf-8") as fp:
                fp.write(export_capture_json(self._current_capture))
            self.statusBar().showMessage(f"已导出 JSON: {path}")

    def _export_current_c(self) -> None:
        if not self._current_capture:
            QMessageBox.information(self, "无波形", "请先捕获或选中一个波形。")
            return
        path, _ = QFileDialog.getSaveFileName(
            self, "导出 C 脉冲数组", f"ir_capture_{self._current_capture.capture_id}.h", "C Header (*.h *.c)"
        )
        if path:
            with open(path, "w", encoding="utf-8") as fp:
                fp.write(export_capture_c_array(self._current_capture))
            self.statusBar().showMessage(f"已导出 C 数组: {path}")

    def _copy_current_c(self) -> None:
        if not self._current_capture:
            QMessageBox.information(self, "无波形", "请先捕获或选中一个波形。")
            return
        QApplication.clipboard().setText(export_capture_c_array(self._current_capture))
        self.statusBar().showMessage("已复制 C99 ir_pulse_t[] 数组到剪贴板")

    def _clear_history(self) -> None:
        self._captures.clear()
        self._worker_cap_map.clear()
        self._current_capture = None
        self.tbl_history.setRowCount(0)
        self.tbl_bytes.setRowCount(0)
        self.cmb_diff_a.clear()
        self.cmb_diff_b.clear()
        self.oscilloscope.set_capture(None)
        self.lbl_cap_summary.setText("未选择波形")
        self._update_apply_proto_button()

    def _save_console_log(self) -> None:
        path, _ = QFileDialog.getSaveFileName(self, "保存串口日志", "esp32_serial.log", "Log Files (*.log *.txt)")
        if path:
            with open(path, "w", encoding="utf-8") as fp:
                fp.write(self.txt_console.toPlainText())
            self.statusBar().showMessage(f"日志已保存: {path}")

    def closeEvent(self, event) -> None:
        if self._worker is not None and self._worker.isRunning():
            self._worker.stop()
            self._worker.wait(1500)
        super().closeEvent(event)
