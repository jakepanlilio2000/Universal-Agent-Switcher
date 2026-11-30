#pragma once

#include <QColor>
#include <QConicalGradient>
#include <QLinearGradient>
#include <QPointF>
#include <QString>
#include <cmath>
#include <vector>

struct ThemePalette {
    QString id;
    QString displayName;
    bool animatedBorder{false};
    bool monochrome{false};
    QColor windowBg;
    QColor windowStaticBorder;
    QString cardBg;
    QString cardLiveBg;
    QString cardBorder;
    QString cardLiveStaticBorder;
    QString meterPanelBg;
    QString meterPanelBorder;
    QString progressBg;
    QString buttonBg;
    QString buttonBorder;
    QString buttonHoverBg;
    QString buttonHoverBorder;
    QString primaryButtonCss;
    std::vector<QColor> chromaStops;
};

namespace WidgetThemes {

inline QString defaultThemeId()
{
    return QStringLiteral("black_chroma");
}

inline const std::vector<ThemePalette> &allThemes()
{
    static const std::vector<ThemePalette> themes = {
        {
            QStringLiteral("black_chroma"),
            QStringLiteral("Black Chroma"),
            true,
            false,
            QColor(5, 5, 7),
            QColor(31, 32, 43),
            QStringLiteral("#0B0B0F"),
            QStringLiteral("#10111A"),
            QStringLiteral("#1F202B"),
            QStringLiteral("transparent"),
            QStringLiteral("#07070B"),
            QStringLiteral("#191A24"),
            QStringLiteral("#030305"),
            QStringLiteral("#0E0E15"),
            QStringLiteral("#242533"),
            QStringLiteral("#181926"),
            QStringLiteral("#434663"),
            QStringLiteral(
                "QPushButton#PrimaryAction {"
                "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #7C3AED, stop:1 #06B6D4);"
                "  border: none;"
                "  border-radius: 5px;"
                "  color: #FFFFFF;"
                "  padding: 2px 6px;"
                "  min-height: 22px;"
                "  font-size: 10px;"
                "  font-weight: 700;"
                "}"
                "QPushButton#PrimaryAction:hover {"
                "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #8B5CF6, stop:1 #22D3EE);"
                "}"
            ),
            {
                QColor(255, 46, 147),
                QColor(139, 92, 246),
                QColor(6, 182, 212),
                QColor(16, 185, 129),
                QColor(245, 158, 11),
                QColor(255, 46, 147)
            }
        },
        {
            QStringLiteral("monochrome"),
            QStringLiteral("Black & White"),
            false,
            true,
            QColor(8, 8, 9),
            QColor(68, 68, 74),
            QStringLiteral("#111113"),
            QStringLiteral("#18181B"),
            QStringLiteral("#2A2A2E"),
            QStringLiteral("#E4E4E7"),
            QStringLiteral("#0B0B0C"),
            QStringLiteral("#242428"),
            QStringLiteral("#1F1F23"),
            QStringLiteral("#141417"),
            QStringLiteral("#34343A"),
            QStringLiteral("#222227"),
            QStringLiteral("#71717A"),
            QStringLiteral(
                "QPushButton#PrimaryAction {"
                "  background-color: #F4F4F5;"
                "  border: 1px solid #FFFFFF;"
                "  border-radius: 5px;"
                "  color: #09090B;"
                "  padding: 2px 6px;"
                "  min-height: 22px;"
                "  font-size: 10px;"
                "  font-weight: 700;"
                "}"
                "QPushButton#PrimaryAction:hover { background-color: #FFFFFF; }"
            ),
            {}
        },
        {
            QStringLiteral("chroma"),
            QStringLiteral("Chroma"),
            true,
            false,
            QColor(14, 16, 26),
            QColor(42, 47, 74),
            QStringLiteral("#141724"),
            QStringLiteral("#181C2E"),
            QStringLiteral("#2A2F4A"),
            QStringLiteral("transparent"),
            QStringLiteral("#0D101B"),
            QStringLiteral("#232842"),
            QStringLiteral("#0B0D16"),
            QStringLiteral("#141724"),
            QStringLiteral("#2A2F4A"),
            QStringLiteral("#1F243A"),
            QStringLiteral("#4C5682"),
            QStringLiteral(
                "QPushButton#PrimaryAction {"
                "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #7C3AED, stop:1 #06B6D4);"
                "  border: none;"
                "  border-radius: 5px;"
                "  color: #FFFFFF;"
                "  padding: 2px 6px;"
                "  min-height: 22px;"
                "  font-size: 10px;"
                "  font-weight: 700;"
                "}"
                "QPushButton#PrimaryAction:hover {"
                "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #8B5CF6, stop:1 #22D3EE);"
                "}"
            ),
            {
                QColor(255, 46, 147),
                QColor(139, 92, 246),
                QColor(6, 182, 212),
                QColor(16, 185, 129),
                QColor(245, 158, 11),
                QColor(255, 46, 147)
            }
        },
        {
            QStringLiteral("cyberpunk"),
            QStringLiteral("Cyberpunk"),
            true,
            false,
            QColor(10, 6, 20),
            QColor(59, 30, 109),
            QStringLiteral("#140D26"),
            QStringLiteral("#1D1238"),
            QStringLiteral("#3B1E6D"),
            QStringLiteral("transparent"),
            QStringLiteral("#0D081B"),
            QStringLiteral("#2E1856"),
            QStringLiteral("#080511"),
            QStringLiteral("#150E29"),
            QStringLiteral("#47247E"),
            QStringLiteral("#221642"),
            QStringLiteral("#7C3AED"),
            QStringLiteral(
                "QPushButton#PrimaryAction {"
                "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #EC4899, stop:1 #06B6D4);"
                "  border: none;"
                "  border-radius: 5px;"
                "  color: #FFFFFF;"
                "  padding: 2px 6px;"
                "  min-height: 22px;"
                "  font-size: 10px;"
                "  font-weight: 700;"
                "}"
                "QPushButton#PrimaryAction:hover {"
                "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #F472B6, stop:1 #22D3EE);"
                "}"
            ),
            {
                QColor(255, 0, 127),
                QColor(168, 85, 247),
                QColor(0, 240, 255),
                QColor(250, 204, 21),
                QColor(255, 0, 127)
            }
        },
        {
            QStringLiteral("emerald"),
            QStringLiteral("Emerald Matrix"),
            true,
            false,
            QColor(6, 15, 12),
            QColor(29, 61, 50),
            QStringLiteral("#0C1A15"),
            QStringLiteral("#10241D"),
            QStringLiteral("#1D3D32"),
            QStringLiteral("transparent"),
            QStringLiteral("#08130F"),
            QStringLiteral("#163027"),
            QStringLiteral("#040A08"),
            QStringLiteral("#0D1B16"),
            QStringLiteral("#1F4538"),
            QStringLiteral("#142B23"),
            QStringLiteral("#10B981"),
            QStringLiteral(
                "QPushButton#PrimaryAction {"
                "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #059669, stop:1 #14B8A6);"
                "  border: none;"
                "  border-radius: 5px;"
                "  color: #FFFFFF;"
                "  padding: 2px 6px;"
                "  min-height: 22px;"
                "  font-size: 10px;"
                "  font-weight: 700;"
                "}"
                "QPushButton#PrimaryAction:hover {"
                "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #10B981, stop:1 #2DD4BF);"
                "}"
            ),
            {
                QColor(16, 185, 129),
                QColor(52, 211, 153),
                QColor(6, 182, 212),
                QColor(5, 150, 105),
                QColor(16, 185, 129)
            }
        },
        {
            QStringLiteral("midnight"),
            QStringLiteral("Midnight Black"),
            false,
            false,
            QColor(5, 5, 7),
            QColor(39, 41, 54),
            QStringLiteral("#0C0D12"),
            QStringLiteral("#111524"),
            QStringLiteral("#22242E"),
            QStringLiteral("#60A5FA"),
            QStringLiteral("#07080B"),
            QStringLiteral("#1A1C24"),
            QStringLiteral("#030305"),
            QStringLiteral("#0E0F15"),
            QStringLiteral("#262834"),
            QStringLiteral("#181A24"),
            QStringLiteral("#3F4356"),
            QStringLiteral(
                "QPushButton#PrimaryAction {"
                "  background-color: #2563EB;"
                "  border: none;"
                "  border-radius: 5px;"
                "  color: #FFFFFF;"
                "  padding: 2px 6px;"
                "  min-height: 22px;"
                "  font-size: 10px;"
                "  font-weight: 700;"
                "}"
                "QPushButton#PrimaryAction:hover { background-color: #3B82F6; }"
            ),
            {}
        },
        {
            QStringLiteral("slate"),
            QStringLiteral("Classic Slate"),
            false,
            false,
            QColor(23, 24, 34),
            QColor(51, 65, 85),
            QStringLiteral("#212330"),
            QStringLiteral("#23283B"),
            QStringLiteral("#323548"),
            QStringLiteral("#3B82F6"),
            QStringLiteral("#181A26"),
            QStringLiteral("#2A2D3E"),
            QStringLiteral("#11131D"),
            QStringLiteral("#212330"),
            QStringLiteral("#334155"),
            QStringLiteral("#2D3043"),
            QStringLiteral("#475569"),
            QStringLiteral(
                "QPushButton#PrimaryAction {"
                "  background-color: #10B981;"
                "  border: none;"
                "  border-radius: 5px;"
                "  color: #FFFFFF;"
                "  padding: 2px 6px;"
                "  min-height: 22px;"
                "  font-size: 10px;"
                "  font-weight: 700;"
                "}"
                "QPushButton#PrimaryAction:hover { background-color: #059669; }"
            ),
            {}
        }
    };
    return themes;
}

inline QString normalizeId(const QString &rawId)
{
    const QString cleaned = rawId.trimmed().toLower();
    for (const auto &theme : allThemes()) {
        if (theme.id == cleaned) {
            return theme.id;
        }
    }
    return defaultThemeId();
}

inline const ThemePalette &paletteForId(const QString &rawId)
{
    const QString norm = normalizeId(rawId);
    const auto &themes = allThemes();
    for (const auto &theme : themes) {
        if (theme.id == norm) {
            return theme;
        }
    }
    return themes.front();
}

inline QConicalGradient buildConicalGradient(const QPointF &center, double phaseDegrees, const ThemePalette &palette)
{
    QConicalGradient gradient(center, phaseDegrees);
    const auto &stops = palette.chromaStops;
    if (stops.size() >= 2) {
        const size_t count = stops.size();
        for (size_t i = 0; i < count; ++i) {
            const qreal pos = static_cast<qreal>(i) / static_cast<qreal>(count - 1);
            gradient.setColorAt(pos, stops[i]);
        }
    } else {
        gradient.setColorAt(0.0, palette.windowStaticBorder);
        gradient.setColorAt(1.0, palette.windowStaticBorder);
    }
    return gradient;
}

inline QLinearGradient buildHeaderAccentGradient(qreal x1, qreal x2, qreal y, double phaseDegrees, const ThemePalette &palette)
{
    QLinearGradient accent(x1, y, x2, y);
    const auto &stops = palette.chromaStops;
    if (stops.size() >= 3) {
        const size_t uniqueCount = stops.size() - 1;
        const double normalized = std::fmod(std::fmod(phaseDegrees, 360.0) + 360.0, 360.0) / 360.0;
        const double scaled = normalized * static_cast<double>(uniqueCount);
        const size_t baseIdx = static_cast<size_t>(scaled) % uniqueCount;
        const double frac = scaled - std::floor(scaled);
        auto sampleColor = [&](size_t offset) {
            const QColor &a = stops[(baseIdx + offset) % uniqueCount];
            const QColor &b = stops[(baseIdx + offset + 1) % uniqueCount];
            const int r = static_cast<int>(a.red() + (b.red() - a.red()) * frac);
            const int g = static_cast<int>(a.green() + (b.green() - a.green()) * frac);
            const int bl = static_cast<int>(a.blue() + (b.blue() - a.blue()) * frac);
            return QColor(r, g, bl, 175);
        };
        accent.setColorAt(0.0, sampleColor(0));
        accent.setColorAt(0.5, sampleColor(1));
        accent.setColorAt(1.0, sampleColor(2));
    } else {
        accent.setColorAt(0.0, palette.windowStaticBorder);
        accent.setColorAt(1.0, palette.windowStaticBorder);
    }
    return accent;
}

}
