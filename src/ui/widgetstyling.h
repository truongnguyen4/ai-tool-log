// Shared one-shot styling helpers for QtWidgets used across controllers.
// Each helper bundles a stylesheet string + theme-color resolution that
// would otherwise be copy-pasted between unrelated setup() methods.
#pragma once

#include "colorscheme.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QLabel>
#include <QTextDocument>
#include <QVBoxLayout>

namespace WidgetStyling {

// Show @p text in an empty text view, in the interface's caption style.
// A placeholder text would be drawn in the view's own font, which follows
// Settings → Font (it may be a tiny log font); this hint does not. It hides
// itself while the view holds text and lets clicks through. Works for
// QTextEdit and QPlainTextEdit.
template <typename TextView>
QLabel *addEmptyStateHint(TextView *view, const QString &text)
{
    auto *hint = new QLabel(text, view->viewport());
    hint->setObjectName(QStringLiteral("emptyStateHint"));
    hint->setProperty("role", QStringLiteral("caption"));   // = UiComponents::Label::caption
    hint->setWordWrap(true);
    hint->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto *layout = new QVBoxLayout(view->viewport());
    layout->setContentsMargins(10, 8, 10, 8);
    layout->addWidget(hint);
    layout->addStretch();
    const auto update = [view, hint] { hint->setVisible(view->document()->isEmpty()); };
    QObject::connect(view->document(), &QTextDocument::contentsChanged, hint, update);
    update();
    return hint;
}

// Apply the standard themed completer-popup stylesheet (background, text,
// border, selection colors from ColorScheme). Used by ConfigurationController
// and DumpsysController.
inline void styleCompleterPopup(QAbstractItemView *popup)
{
    if (!popup) return;
    const auto &cs = ColorScheme::instance();
    popup->setStyleSheet(QStringLiteral(
        "QListView {"
        "    background-color: %1;"
        "    color: %2;"
        "    border: 1px solid %3;"
        "    selection-background-color: %4;"
        "    selection-color: #ffffff;"
        "}").arg(
            ColorScheme::toHex(cs.panelBackground()),
            ColorScheme::toHex(cs.text()),
            ColorScheme::toHex(cs.border()),
            ColorScheme::toHex(cs.accent())));
}

} // namespace WidgetStyling
