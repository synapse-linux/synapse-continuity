// SPDX-License-Identifier: MIT
#include "localization.h"

#include <QCoreApplication>
#include <QFile>
#include <QGuiApplication>
#include <QLocale>
#include <QRegularExpression>

ContinuityLocalization::ContinuityLocalization(QObject *parent) : QObject(parent) {}

ContinuityLocalization::~ContinuityLocalization() {
    if (m_localeInstalled) {
        QCoreApplication::removeTranslator(&m_localeTranslator);
    }
    if (m_fallbackInstalled) {
        QCoreApplication::removeTranslator(&m_fallbackTranslator);
    }
}

bool ContinuityLocalization::loadLocaleList() {
    if (!m_locales.isEmpty()) return true;
    QFile file(QStringLiteral(":/i18n/locales.txt"));
    if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > 4096) {
        return false;
    }
    const QString content = QString::fromUtf8(file.readAll());
    const QStringList lines = content.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    static const QRegularExpression identifierRe(
        QStringLiteral("^[A-Za-z]{2,3}(?:_[A-Za-z0-9]{2,8}|@[A-Za-z0-9]{2,16})?$"));
    QStringList parsed;
    for (const QString &line : lines) {
        const QString value = line.trimmed();
        if (!identifierRe.match(value).hasMatch() || parsed.contains(value)) {
            return false;
        }
        parsed.append(value);
    }
    if (parsed.size() != 64 || !parsed.contains(QStringLiteral("en_US"))) {
        return false;
    }
    m_locales = parsed;
    return true;
}

QString ContinuityLocalization::normalize(const QString &requestedLocale) const {
    const QString trimmed = requestedLocale.trimmed();
    static const QRegularExpression requestRe(
        QStringLiteral("^[A-Za-z]{2,3}(?:[-_][A-Za-z0-9]{2,8})?(?:\\.[A-Za-z0-9_-]{1,32})?"
                       "(?:@[A-Za-z][A-Za-z0-9_-]{0,31})?$"));
    if (trimmed.isEmpty() || trimmed.toUtf8().size() > 64 ||
        !requestRe.match(trimmed).hasMatch()) {
        return QStringLiteral("en_US");
    }

    const qsizetype modIdx = trimmed.indexOf(QLatin1Char('@'));
    QString stem = modIdx >= 0 ? trimmed.left(modIdx) : trimmed;
    const QString modifier = modIdx >= 0 ? trimmed.mid(modIdx + 1).toLower() : QString();
    const qsizetype encIdx = stem.indexOf(QLatin1Char('.'));
    if (encIdx >= 0) {
        stem.truncate(encIdx);
    }
    stem.replace(QLatin1Char('-'), QLatin1Char('_'));
    const QStringList parts = stem.split(QLatin1Char('_'));
    if (parts.isEmpty() || parts.size() > 2) {
        return QStringLiteral("en_US");
    }
    const QString language = parts.constFirst().toLower();
    const QString region = parts.size() == 2 ? parts.at(1).toUpper() : QString();

    QStringList candidates;
    const auto addCandidate = [&candidates](const QString &c) {
        if (!c.isEmpty() && !candidates.contains(c)) candidates.append(c);
    };
    const QString regional =
        region.isEmpty() ? language : (language + QLatin1Char('_') + region);
    if (!modifier.isEmpty()) {
        addCandidate(regional + QLatin1Char('@') + modifier);
        addCandidate(language + QLatin1Char('@') + modifier);
    }
    addCandidate(regional);
    addCandidate(language);

    if (language == QStringLiteral("en")) addCandidate(QStringLiteral("en_US"));
    else if (language == QStringLiteral("cs")) addCandidate(QStringLiteral("cs_CZ"));
    else if (language == QStringLiteral("fi")) addCandidate(QStringLiteral("fi_FI"));
    else if (language == QStringLiteral("it")) addCandidate(QStringLiteral("it_IT"));
    else if (language == QStringLiteral("tr")) addCandidate(QStringLiteral("tr_TR"));

    for (const QString &cand : candidates) {
        for (const QString &pinned : m_locales) {
            if (pinned.compare(cand, Qt::CaseInsensitive) == 0) {
                return pinned;
            }
        }
    }
    return QStringLiteral("en_US");
}

bool ContinuityLocalization::isRtlLocale(const QString &localeId) {
    const QString base = localeId.section(QLatin1Char('_'), 0, 0)
                                 .section(QLatin1Char('@'), 0, 0)
                                 .toLower();
    if (base == QStringLiteral("ar") || base == QStringLiteral("fa") ||
        base == QStringLiteral("he")) {
        return true;
    }
    return QLocale(localeId).textDirection() == Qt::RightToLeft;
}

bool ContinuityLocalization::initialize(const QString &requestedLocale) {
    if (!loadLocaleList()) return false;
    const QString requested =
        requestedLocale.isEmpty() ? QLocale::system().name() : requestedLocale;
    return setLocale(requested);
}

bool ContinuityLocalization::setLocale(const QString &requestedLocale) {
    if (!loadLocaleList()) return false;
    const QString selected = normalize(requestedLocale);

    if (m_localeInstalled) {
        QCoreApplication::removeTranslator(&m_localeTranslator);
        m_localeInstalled = false;
    }
    if (m_fallbackInstalled) {
        QCoreApplication::removeTranslator(&m_fallbackTranslator);
        m_fallbackInstalled = false;
    }

    const QString fallbackPath = QStringLiteral(":/i18n/synapse-continuity_en_US.qm");
    if (!QFile::exists(fallbackPath) || !m_fallbackTranslator.load(fallbackPath)) {
        return false;
    }
    m_fallbackInstalled = QCoreApplication::installTranslator(&m_fallbackTranslator);
    if (!m_fallbackInstalled) {
        return false;
    }

    QString activeLocale = QStringLiteral("en_US");
    if (selected != QStringLiteral("en_US")) {
        const QString targetPath =
            QStringLiteral(":/i18n/synapse-continuity_%1.qm").arg(selected);
        if (QFile::exists(targetPath)) {
            activeLocale = selected;
            // Empty unfinished fallback .qm catalogs may contain 0 translated entries
            // and return false from QTranslator::load; fallbackTranslator handles all IDs.
            if (m_localeTranslator.load(targetPath) && !m_localeTranslator.isEmpty()) {
                m_localeInstalled = QCoreApplication::installTranslator(&m_localeTranslator);
            }
        }
    }

    m_currentLocale = activeLocale;
    m_rightToLeft = isRtlLocale(m_currentLocale);
    if (qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        QGuiApplication::setLayoutDirection(m_rightToLeft ? Qt::RightToLeft : Qt::LeftToRight);
    }
    ++m_revision;
    emit localeChanged();
    return true;
}

QString ContinuityLocalization::text(const char *translationId) const {
    return qtTrId(translationId);
}
