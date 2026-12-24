// SPDX-License-Identifier: GPL-3.0-or-later
#include "names.h"

#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace icloud {

QString nameFromCloud(const QString &name)
{
    QString result = name.normalized(QString::NormalizationForm_C);
    result.replace(u'/', u':');
    if (result == "."_L1 || result == ".."_L1)
        result.prepend(u'_');
    return result;
}

QString nameToCloud(const QString &name)
{
    return name.normalized(QString::NormalizationForm_C);
}

namespace {

QString beforeExtension(const QString &name, const QString &suffix)
{
    const qsizetype dot = name.lastIndexOf(u'.');
    return dot > 0 ? name.first(dot) + suffix + name.sliced(dot) : name + suffix;
}

} // namespace

QString numberedName(const QString &name, int number)
{
    return beforeExtension(name, u' ' + QString::number(number));
}

QString markedName(const QString &name, const QString &mark)
{
    return beforeExtension(name, u" ("_s + mark + u')');
}

bool isScratchName(const QString &name)
{
    static const QRegularExpression scratch(
        uR"(^(\.~lock\..*#|~\$.*|\.goutputstream-.*|\.sb-.*|\..*\.sw[a-p]|\..*\.kate-swp|4913|\.directory|\.DS_Store|\.fuse_hidden.*|.*\.(part|partial|crdownload|kate-swp|tmp))$)"_s,
        QRegularExpression::CaseInsensitiveOption);
    return scratch.matchView(name).hasMatch();
}

} // namespace icloud
