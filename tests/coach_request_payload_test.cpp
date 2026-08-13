#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#define private public
#include "deepseek_coach.h"
#undef private

int main(int argc, char *argv[])
{
    QCoreApplication application(argc, argv);

    PikafishAnalyzer::AnalysisResult analysis;
    analysis.ply = 12;
    analysis.actualMove = QStringLiteral("a3a4");
    analysis.bestMove = QStringLiteral("b2b3");
    analysis.actualNotation = QString::fromUtf8(u8"炮二平五");
    analysis.bestNotation = QString::fromUtf8(u8"车九进一");
    analysis.boardBefore = QStringLiteral("RAW_BOARD_MUST_NOT_LEAK");
    analysis.bestScore = 35;
    analysis.actualScore = -80;
    analysis.scoreLoss = 115;
    analysis.category = QStringLiteral("blunder");
    analysis.thinkingTimeMs = 1500;
    analysis.actualPrincipalVariation = QString::fromUtf8(u8"炮二平五 马８进７");
    analysis.principalVariation = QString::fromUtf8(u8"车九进一 车１平２");
    analysis.alternativeMoves = {"h2e2", "b0c2"};
    analysis.alternativeScores = {20, 8};
    analysis.alternativeNotations = {QString::fromUtf8(u8"炮二平五备选"), QString::fromUtf8(u8"马八进七")};
    analysis.alternativeVariations = {QString::fromUtf8(u8"炮二平五备选 马８进７"),
                                      QString::fromUtf8(u8"马八进七 车１平２")};
    analysis.evalBeforeText = QString::fromUtf8(u8"红方稍优");
    analysis.evalAfterText = QString::fromUtf8(u8"黑方稍优");
    analysis.turningPointText = QString::fromUtf8(u8"【转折】这一步让局面从红方稍优变为黑方稍优");
    analysis.captureText = QString::fromUtf8(u8"本步吃掉了对方一个棋子");
    analysis.checkText = QString::fromUtf8(u8"本步将军，对方正被将军");
    analysis.materialText = QString::fromUtf8(u8"子力对比：双方持平");

    GameDatabase::TrainingStats stats;
    DeepSeekCoach::Request request{analysis, stats, QStringLiteral("我只看到一步将军")};
    const QJsonArray messages = QJsonDocument::fromJson(
        DeepSeekCoach::makeRequestBody(request)).object().value("messages").toArray();
    if (messages.size() != 2) return 1;

    const QString system = messages.at(0).toObject().value("content").toString();
    const QString user = messages.at(1).toObject().value("content").toString();
    if (user.contains(analysis.actualMove) || user.contains(analysis.bestMove)
        || user.contains(analysis.boardBefore)) {
        return 2;
    }
    if (!user.contains(analysis.actualNotation) || !user.contains(analysis.bestNotation)
        || !user.contains(analysis.actualPrincipalVariation)
        || !user.contains(analysis.principalVariation)) {
        return 3;
    }
    if (!system.contains(QString::fromUtf8(u8"不得根据记忆、坐标棋谱或棋盘编码推测棋子位置"))) {
        return 4;
    }
    if (!system.contains(QString::fromUtf8(u8"你的解释必须落实到具体的子力后果"))) {
        return 5;
    }
    if (!user.contains(QString::fromUtf8(u8"候选方案"))) {
        return 6;
    }
    if (!user.contains(QString::fromUtf8(u8"炮二平五备选"))
        || !user.contains(QString::fromUtf8(u8"马八进七"))) {
        return 7;
    }
    if (!user.contains(QString::fromUtf8(u8"思考时间：1500 毫秒"))
        || !user.contains(QString::fromUtf8(u8"实战后惩罚线（深度搜索"))) {
        return 8;
    }
    // 定性化：提示词不再出现具体评分数字
    if (user.contains(QString::fromUtf8(u8"最佳评分：35"))
        || user.contains(QString::fromUtf8(u8"局面损失：115"))
        || user.contains(QString::fromUtf8(u8"实际评分：-80"))) {
        return 9;
    }
    if (!user.contains(QString::fromUtf8(u8"落子前局面评价：红方稍优"))
        || !user.contains(QString::fromUtf8(u8"实战后局面评价：黑方稍优"))
        || !user.contains(QString::fromUtf8(u8"本步事实（引擎已验证）"))
        || !user.contains(QString::fromUtf8(u8"【转折】"))
        || !user.contains(QString::fromUtf8(u8"子力对比：双方持平"))) {
        return 10;
    }
    if (!system.contains(QString::fromUtf8(u8"输出中禁止引用或改写任何评分数字"))) {
        return 11;
    }
    return 0;
}
