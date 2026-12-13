"""LCD presentation keeps native pixels separate from physical panel geometry."""

from PySide6.QtCore import QRectF, QSize, Qt
from PySide6.QtGui import QColor, QImage, QPainter, QPen
from PySide6.QtWidgets import QWidget

BACKLIGHT_COLORS = {
    "Orange": QColor("#ff8b24"),
    "Yellow": QColor("#ffc62b"),
    "Red": QColor("#ff3022"),
}

INFERRED_SERIAL_COLORS = {
    0x00: "Off",
    0x01: "Yellow",
    0x02: "Red",
    0x1C: "Orange",
}

INFERRED_LOWER_COLORS = {0x00: "Off", 0xE0: "Orange"}

UPPER_BACKLIGHT_ROWS = 65
LCD_AMBIENT_COLOR = QColor("#0b0c0d")
LCD_BACKLIGHT_LEAKAGE = 0.14


def serial_backlights(state):
    if not state["known"] or state["bits"] != 32:
        return "Unknown", "Unknown"
    value = (state["data"] >> 16) & 0xFF
    return (
        INFERRED_SERIAL_COLORS.get(value & 0x1F, "Unknown"),
        INFERRED_LOWER_COLORS.get(value & 0xE0, "Unknown"),
    )


def bitmap_image(pixels, width, height, color="Orange", max_value=1, *, backlit=False):
    if width < 1 or height < 1 or len(pixels) != width * height:
        raise ValueError("Pixel buffer does not match bitmap dimensions")
    if max_value not in (1, 3, 255) or any(value > max_value for value in pixels):
        raise ValueError("Pixel levels do not match the bitmap depth")
    background = QColor("#170b03")
    if color == "Off":
        foreground = background
    elif color == "Unknown":
        foreground = QColor("#aaaaaa")
    else:
        foreground = BACKLIGHT_COLORS[color]
    if backlit:
        if color == "Off":
            foreground = LCD_AMBIENT_COLOR
        # A transmissive LCD leaks some illumination through inactive pixels as well.
        background = QColor(
            round(LCD_AMBIENT_COLOR.red() + (foreground.red() - LCD_AMBIENT_COLOR.red()) * LCD_BACKLIGHT_LEAKAGE),
            round(LCD_AMBIENT_COLOR.green() + (foreground.green() - LCD_AMBIENT_COLOR.green()) * LCD_BACKLIGHT_LEAKAGE),
            round(LCD_AMBIENT_COLOR.blue() + (foreground.blue() - LCD_AMBIENT_COLOR.blue()) * LCD_BACKLIGHT_LEAKAGE),
        )
    image = QImage(pixels, width, height, width, QImage.Format.Format_Indexed8).copy()
    image.setColorTable(
        [
            QColor(
                round(background.red() + (foreground.red() - background.red()) * value / max_value),
                round(background.green() + (foreground.green() - background.green()) * value / max_value),
                round(background.blue() + (foreground.blue() - background.blue()) * value / max_value),
            ).rgb()
            for value in range(max_value + 1)
        ]
    )
    return image


def panel_image(pixels, width, height, upper_color, lower_color, max_value):
    image = bitmap_image(pixels, width, height, lower_color, max_value, backlit=True).convertToFormat(
        QImage.Format.Format_RGB32
    )
    upper = bitmap_image(pixels, width, height, upper_color, max_value, backlit=True)
    painter = QPainter(image)
    # The two light sources are separate; their physical boundary is still inferred from the warning viewport.
    area = QRectF(0, 0, width, min(UPPER_BACKLIGHT_ROWS, height))
    painter.drawImage(area, upper, area)
    painter.end()
    return image


class PanelView(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self.upper_color = "Unknown"
        self.lower_color = "Unknown"
        self.frame_pixels = b""
        self.frame_size = (0, 0)
        self.frame_image = QImage()
        self.setMinimumSize(340, 180)

    def sizeHint(self):
        return QSize(600, 560)

    def set_live_frame(self, pixels, width, height):
        self.frame_pixels = pixels
        self.frame_size = (width, height)
        self.refresh_frame()

    def refresh_frame(self):
        if not self.frame_pixels:
            return
        width, height = self.frame_size
        self.frame_image = panel_image(
            self.frame_pixels, width, height, self.upper_color, self.lower_color, max_value=255
        )
        self.update()

    def paint_raster(self, painter, image):
        if image.isNull():
            painter.setPen(QColor("#c2b9ae"))
            painter.drawText(self.rect(), Qt.AlignmentFlag.AlignCenter, "No image")
            return
        width, height = image.width(), image.height()
        scale = max(1, min((self.width() - 24) // width, (self.height() - 24) // height))
        target = QRectF(
            (self.width() - width * scale) / 2, (self.height() - height * scale) / 2, width * scale, height * scale
        )
        painter.setPen(QPen(QColor("#45474a"), 1))
        painter.setBrush(QColor("#191a1b"))
        painter.drawRoundedRect(target.adjusted(-10, -10, 10, 10), 8, 8)
        painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform, False)
        painter.drawImage(target, image)

    def paintEvent(self, event):
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        painter.fillRect(self.rect(), QColor("#0d1013"))
        self.paint_raster(painter, self.frame_image)
