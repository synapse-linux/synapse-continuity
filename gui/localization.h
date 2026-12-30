// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_LOCALIZATION_H
#define SYNAPSE_CONTINUITY_LOCALIZATION_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTranslator>

// Bounded, package-owned localization manager for Synapse Continuity GUIs.
// Supports all 64 pinned CachyOS/Synapse release locales with deterministic
// en_US fallback, typed translation IDs, and RTL layout direction support.
class ContinuityLocalization final : public QObject {
    Q_OBJECT

    Q_PROPERTY(QString localeId READ localeId NOTIFY localeChanged)
    Q_PROPERTY(QStringList availableLocales READ availableLocales CONSTANT)
    Q_PROPERTY(bool rightToLeft READ rightToLeft NOTIFY localeChanged)
    Q_PROPERTY(int revision READ revision NOTIFY localeChanged)

public:
    explicit ContinuityLocalization(QObject *parent = nullptr);
    ~ContinuityLocalization() override;

    QString localeId() const { return m_currentLocale; }
    QStringList availableLocales() const { return m_locales; }
    bool rightToLeft() const { return m_rightToLeft; }
    int revision() const { return m_revision; }

    Q_INVOKABLE bool initialize(const QString &requestedLocale = QString());
    Q_INVOKABLE bool setLocale(const QString &requestedLocale);
    QString text(const char *translationId) const;

signals:
    void localeChanged();

private:
    bool loadLocaleList();
    QString normalize(const QString &requestedLocale) const;
    static bool isRtlLocale(const QString &localeId);

    QTranslator m_fallbackTranslator;
    QTranslator m_localeTranslator;
    QStringList m_locales;
    QString m_currentLocale = QStringLiteral("en_US");
    bool m_rightToLeft = false;
    bool m_fallbackInstalled = false;
    bool m_localeInstalled = false;
    int m_revision = 0;
};

#endif
