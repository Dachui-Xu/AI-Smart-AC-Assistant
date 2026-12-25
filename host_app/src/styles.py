"""Refined dark and light Qt Stylesheets (QSS) for AI Smart AC Assistant Studio."""

DARK_QSS = """
QMainWindow, QWidget {
    background-color: #0d1117;
    color: #e6edf3;
    font-family: "Segoe UI", "PingFang SC", "Microsoft YaHei", sans-serif;
    font-size: 13px;
}
QGroupBox {
    background-color: #161b22;
    border: 1px solid #30363d;
    border-radius: 8px;
    margin-top: 10px;
    padding: 12px 10px 10px 10px;
    font-weight: 600;
}
QGroupBox::title {
    subcontrol-origin: margin;
    subcontrol-position: top left;
    left: 10px;
    padding: 0 6px;
    color: #8b949e;
}
QPushButton {
    background-color: #21262d;
    color: #e6edf3;
    border: 1px solid #30363d;
    border-radius: 6px;
    padding: 5px 12px;
    font-weight: 500;
}
QPushButton:hover {
    background-color: #30363d;
    border-color: #484f58;
}
QPushButton:pressed {
    background-color: #1f242c;
}
QPushButton:disabled {
    color: #6e7681;
    background-color: #161b22;
}
QPushButton[accent="primary"] {
    background-color: #1f6feb;
    border-color: #388bfd;
    color: #ffffff;
}
QPushButton[accent="primary"]:hover {
    background-color: #388bfd;
}
QPushButton[accent="success"] {
    background-color: #238636;
    border-color: #2ea043;
    color: #ffffff;
}
QPushButton[accent="success"]:hover {
    background-color: #2ea043;
}
QPushButton[accent="danger"] {
    background-color: #b62324;
    border-color: #da3633;
    color: #ffffff;
}
QPushButton[accent="danger"]:hover {
    background-color: #da3633;
}
QLineEdit, QComboBox, QSpinBox {
    background-color: #0d1117;
    color: #e6edf3;
    border: 1px solid #30363d;
    border-radius: 6px;
    padding: 4px 8px;
}
QLineEdit:focus, QComboBox:focus, QSpinBox:focus {
    border-color: #388bfd;
}
QPlainTextEdit, QTextEdit {
    background-color: #0d1117;
    color: #c9d1d9;
    border: 1px solid #30363d;
    border-radius: 6px;
    font-family: "Cascadia Mono", "Consolas", "Menlo", monospace;
    font-size: 12px;
}
QTabWidget::pane {
    border: 1px solid #30363d;
    border-radius: 8px;
    background-color: #161b22;
    padding: 6px;
}
QTabBar::tab {
    background-color: #0d1117;
    color: #8b949e;
    border: 1px solid #30363d;
    border-bottom: none;
    border-top-left-radius: 6px;
    border-top-right-radius: 6px;
    padding: 6px 14px;
    margin-right: 3px;
}
QTabBar::tab:selected {
    background-color: #161b22;
    color: #e6edf3;
    font-weight: 600;
}
QTableWidget {
    background-color: #0d1117;
    alternate-background-color: #161b22;
    gridline-color: #21262d;
    border: 1px solid #30363d;
    border-radius: 6px;
}
QHeaderView::section {
    background-color: #161b22;
    color: #8b949e;
    border: none;
    border-bottom: 1px solid #30363d;
    padding: 5px 8px;
    font-weight: 600;
}
QSlider::groove:horizontal {
    height: 6px;
    background: #30363d;
    border-radius: 3px;
}
QSlider::handle:horizontal {
    width: 14px;
    height: 14px;
    margin: -4px 0;
    border-radius: 7px;
    background: #388bfd;
}
QScrollArea {
    border: none;
}
QStatusBar {
    background-color: #161b22;
    border-top: 1px solid #30363d;
    color: #8b949e;
}
"""

LIGHT_QSS = """
QMainWindow, QWidget {
    background-color: #f6f8fa;
    color: #1f2328;
    font-family: "Segoe UI", "PingFang SC", "Microsoft YaHei", sans-serif;
    font-size: 13px;
}
QGroupBox {
    background-color: #ffffff;
    border: 1px solid #d0d7de;
    border-radius: 8px;
    margin-top: 10px;
    padding: 12px 10px 10px 10px;
    font-weight: 600;
}
QGroupBox::title {
    subcontrol-origin: margin;
    subcontrol-position: top left;
    left: 10px;
    padding: 0 6px;
    color: #57606a;
}
QPushButton {
    background-color: #f6f8fa;
    color: #1f2328;
    border: 1px solid #d0d7de;
    border-radius: 6px;
    padding: 5px 12px;
    font-weight: 500;
}
QPushButton:hover {
    background-color: #eaeef2;
}
QPushButton:disabled {
    color: #8c959f;
}
QPushButton[accent="primary"] {
    background-color: #0969da;
    border-color: #0969da;
    color: #ffffff;
}
QPushButton[accent="primary"]:hover {
    background-color: #0550ae;
}
QPushButton[accent="success"] {
    background-color: #1a7f37;
    border-color: #1a7f37;
    color: #ffffff;
}
QPushButton[accent="danger"] {
    background-color: #cf222e;
    border-color: #cf222e;
    color: #ffffff;
}
QLineEdit, QComboBox, QSpinBox {
    background-color: #ffffff;
    color: #1f2328;
    border: 1px solid #d0d7de;
    border-radius: 6px;
    padding: 4px 8px;
}
QLineEdit:focus, QComboBox:focus, QSpinBox:focus {
    border-color: #0969da;
}
QPlainTextEdit, QTextEdit {
    background-color: #ffffff;
    color: #1f2328;
    border: 1px solid #d0d7de;
    border-radius: 6px;
    font-family: "Cascadia Mono", "Consolas", "Menlo", monospace;
    font-size: 12px;
}
QTabWidget::pane {
    border: 1px solid #d0d7de;
    border-radius: 8px;
    background-color: #ffffff;
    padding: 6px;
}
QTabBar::tab {
    background-color: #eaeef2;
    color: #57606a;
    border: 1px solid #d0d7de;
    border-bottom: none;
    border-top-left-radius: 6px;
    border-top-right-radius: 6px;
    padding: 6px 14px;
    margin-right: 3px;
}
QTabBar::tab:selected {
    background-color: #ffffff;
    color: #1f2328;
    font-weight: 600;
}
QTableWidget {
    background-color: #ffffff;
    alternate-background-color: #f6f8fa;
    gridline-color: #eaeef2;
    border: 1px solid #d0d7de;
    border-radius: 6px;
}
QHeaderView::section {
    background-color: #f6f8fa;
    color: #57606a;
    border: none;
    border-bottom: 1px solid #d0d7de;
    padding: 5px 8px;
    font-weight: 600;
}
QSlider::groove:horizontal {
    height: 6px;
    background: #d0d7de;
    border-radius: 3px;
}
QSlider::handle:horizontal {
    width: 14px;
    height: 14px;
    margin: -4px 0;
    border-radius: 7px;
    background: #0969da;
}
QScrollArea {
    border: none;
}
QStatusBar {
    background-color: #ffffff;
    border-top: 1px solid #d0d7de;
    color: #57606a;
}
"""
