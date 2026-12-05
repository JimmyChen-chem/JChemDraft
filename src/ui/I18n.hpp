// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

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

} // namespace xdc::i18n
