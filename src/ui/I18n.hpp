// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QSettings>
#include <QString>
#include <string>

namespace xdc {
QSettings uiSettings();
}

namespace xdc::i18n {

enum class Language { Chinese, English };
enum class LanguagePreference { System, Chinese, English };

void initialize();
LanguagePreference preference();
void setPreference(LanguagePreference preference);
Language current();
Language resolveSystem();

// Translate the template before substituting values with QString::arg().
QString tr(const char* zhUtf8);
QString tr(Language language, const char* zhUtf8);

// Localize diagnostics from the chemistry engine at the UI boundary.
QString coreMessage(Language language, const std::string& message);

// Inspects a top-level window/dialog and all descendant widgets/actions/tabs/tables in English mode
// (compiled in both Debug and Release for CTest & JCHEMDRAFT_I18N_REPORT=1 verification).
int inspectUi(QObject* root, bool logEachUntranslated = true);

} // namespace xdc::i18n
