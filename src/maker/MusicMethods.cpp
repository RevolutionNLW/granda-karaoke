#include "maker/MusicMethods.h"

namespace maker {

const QList<MusicMethod>& musicMethods()
{
    static const QList<MusicMethod> methods = {
        {QStringLiteral("ensemble"), QStringLiteral("Combined (Two AI Models)"), false},
        {QStringLiteral("roformer"), QStringLiteral("Older Recordings (RoFormer)"), false},
        {QStringLiteral("difference"), QStringLiteral("The First Way (Demucs)"), true},
        {QStringLiteral("stems"), QStringLiteral("The Model's Own Instruments (Demucs)"), true},
    };
    return methods;
}

bool isMusicMethod(const QString& engineName)
{
    for (const MusicMethod& m : musicMethods()) {
        if (m.engineName == engineName)
            return true;
    }
    return false;
}

QString projectMusicMethod(const QString& engineName)
{
    return isMusicMethod(engineName) && engineName != QLatin1String("difference") ? engineName : QString();
}

QString engineMusicMethod(const QString& projectMethod)
{
    return isMusicMethod(projectMethod) ? projectMethod : QStringLiteral("difference");
}

QString musicMethodLabel(const QString& method)
{
    const QString name = engineMusicMethod(method);
    for (const MusicMethod& m : musicMethods()) {
        if (m.engineName == name)
            return m.label;
    }
    return {};
}

QString separationModelFor(const QString& method, const QString& demucs)
{
    const QString name = engineMusicMethod(method);
    if (name == QLatin1String("ensemble"))
        return demucs + QStringLiteral(" + Mel-Band RoFormer (Kim) vocals, averaged; instrumental = original - vocals");
    if (name == QLatin1String("roformer"))
        return QStringLiteral("Mel-Band RoFormer (Kim) vocals; instrumental = original - those vocals "
                              "(voice for timing: %1)")
            .arg(demucs);
    if (name == QLatin1String("stems"))
        return demucs + QStringLiteral("; instrumental = the model's own");
    return demucs + QStringLiteral(" (vocals); instrumental = original - vocals");
}

bool musicMethodNeedsRoformer(const QString& method)
{
    return method == QLatin1String("ensemble") || method == QLatin1String("roformer");
}

} // namespace maker
