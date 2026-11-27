#pragma once

#include <QString>
#include <QVariant>
#include <optional>

// Helper inline dùng chung giữa các DAO để bind/đọc kiểu SQLite nhất quán
// (tránh Qt bind QString() null vào cột TEXT NOT NULL và lặp ternary optional).
namespace SqlBind {

inline QString nonNullText(const QString &s)
{
    return s.isNull() ? QStringLiteral("") : s;
}

inline QVariant nullableText(const QString &s)
{
    return s.isEmpty() ? QVariant() : QVariant(s);
}

inline QVariant optDoubleVariant(const std::optional<double> &v)
{
    return v.has_value() ? QVariant(*v) : QVariant();
}

inline std::optional<double> readOptDouble(const QVariant &v)
{
    return v.isNull() ? std::nullopt : std::optional<double>(v.toDouble());
}

inline QVariant positiveIdOrNull(int id)
{
    return id > 0 ? QVariant(id) : QVariant();
}

} // namespace SqlBind
