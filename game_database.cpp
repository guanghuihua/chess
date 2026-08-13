#include "game_database.h"
#include "pikafish_analyzer.h"

#include <algorithm>

#include <QDateTime>
#include <QDir>
#include <QMap>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QStringList>
#include <QUuid>
#include <QVariant>

namespace {

constexpr int kVariationPlyOffset = 1000000;

bool applyUciMove(XiangqiGame *position, const QString &uciMove)
{
    if (!position || uciMove.size() != 4) return false;
    const int fromCol = uciMove.at(0).unicode() - QChar('a').unicode();
    const int fromRow = QChar('9').unicode() - uciMove.at(1).unicode();
    const int toCol = uciMove.at(2).unicode() - QChar('a').unicode();
    const int toRow = QChar('9').unicode() - uciMove.at(3).unicode();
    return XiangqiGame::inBounds(fromRow, fromCol)
           && XiangqiGame::inBounds(toRow, toCol)
           && position->isLegalMove(fromRow, fromCol, toRow, toCol)
           && position->move(fromRow, fromCol, toRow, toCol);
}

QString variationTheme(const QString &tag)
{
    static const QMap<QString, QString> titles = {
        {QStringLiteral("missed_mate"), QString::fromUtf8(u8"将杀计算")},
        {QStringLiteral("endgame_technique"), QString::fromUtf8(u8"残局技术")},
        {QStringLiteral("missed_threat"), QString::fromUtf8(u8"威胁识别")},
        {QStringLiteral("calculation_depth"), QString::fromUtf8(u8"连续计算")},
        {QStringLiteral("candidate_moves"), QString::fromUtf8(u8"候选着比较")}
    };
    return QString::fromUtf8(u8"画像变式：")
           + titles.value(tag, QString::fromUtf8(u8"局面判断"));
}

} // namespace

GameDatabase::GameDatabase()
    : connection_name_("xiangqi-training-" + QUuid::createUuid().toString(QUuid::WithoutBraces))
{
}

GameDatabase::~GameDatabase()
{
    if (database_.isValid()) {
        database_.close();
    }
    database_ = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection_name_);
}

bool GameDatabase::open(QString *errorMessage)
{
    const QString dataDirectory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!QDir().mkpath(dataDirectory)) {
        if (errorMessage) {
            *errorMessage = QString::fromUtf8(u8"无法创建数据目录：") + dataDirectory;
        }
        return false;
    }

    database_path_ = QDir(dataDirectory).filePath("xiangqi_training.db");
    database_ = QSqlDatabase::addDatabase("QSQLITE", connection_name_);
    database_.setDatabaseName(database_path_);
    if (!database_.open()) {
        if (errorMessage) {
            *errorMessage = database_.lastError().text();
        }
        return false;
    }
    return executeSchema(errorMessage);
}

bool GameDatabase::executeSchema(QString *errorMessage)
{
    const QStringList statements = {
        "CREATE TABLE IF NOT EXISTS users ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL UNIQUE, "
        "created_at TEXT NOT NULL)",

        "CREATE TABLE IF NOT EXISTS favorite_scores ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER NOT NULL, "
        "title TEXT NOT NULL, source_file TEXT NOT NULL, source_format TEXT NOT NULL, "
        "initial_board TEXT, side_to_move TEXT, moves TEXT NOT NULL, raw_content TEXT NOT NULL, "
        "created_at TEXT NOT NULL, FOREIGN KEY(user_id) REFERENCES users(id))",

        "CREATE INDEX IF NOT EXISTS idx_favorite_scores_user ON favorite_scores(user_id, created_at)",

        "INSERT OR IGNORE INTO users(id, name, created_at) "
        "VALUES(1, '默认用户', datetime('now', 'localtime'))",

        "CREATE TABLE IF NOT EXISTS app_state ("
        "key TEXT PRIMARY KEY, value TEXT NOT NULL)",

        "INSERT OR IGNORE INTO app_state(key, value) VALUES('selected_user_id', '1')",

        "CREATE TABLE IF NOT EXISTS games ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER NOT NULL DEFAULT 1, "
        "started_at TEXT NOT NULL, finished_at TEXT, result TEXT NOT NULL DEFAULT 'ongoing', "
        "end_reason TEXT NOT NULL DEFAULT 'normal')",

        "CREATE TABLE IF NOT EXISTS moves ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, game_id INTEGER NOT NULL, ply INTEGER NOT NULL, "
        "side TEXT NOT NULL, from_row INTEGER NOT NULL, from_col INTEGER NOT NULL, "
        "to_row INTEGER NOT NULL, to_col INTEGER NOT NULL, moved_piece TEXT NOT NULL, "
        "captured_piece TEXT, thinking_time_ms INTEGER NOT NULL, board_before TEXT NOT NULL, "
        "board_after TEXT NOT NULL, result_after TEXT NOT NULL, "
        "UNIQUE(game_id, ply), FOREIGN KEY(game_id) REFERENCES games(id))",

        "CREATE TABLE IF NOT EXISTS analyses ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, game_id INTEGER NOT NULL, ply INTEGER NOT NULL, "
        "actual_move TEXT NOT NULL, best_move TEXT NOT NULL, best_score INTEGER NOT NULL, "
        "actual_score INTEGER NOT NULL, score_loss INTEGER NOT NULL, category TEXT NOT NULL, "
        "principal_variation TEXT, raw_principal_variation TEXT, analyzed_at TEXT NOT NULL, "
        "UNIQUE(game_id, ply), FOREIGN KEY(game_id) REFERENCES games(id))",

        "CREATE TABLE IF NOT EXISTS coaching ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, game_id INTEGER NOT NULL, ply INTEGER NOT NULL, "
        "model TEXT NOT NULL, diagnosis TEXT NOT NULL, evidence TEXT NOT NULL, "
        "training_task TEXT NOT NULL, reflection_question TEXT NOT NULL, "
        "weakness_tag TEXT NOT NULL DEFAULT '', weakness_evidence TEXT NOT NULL DEFAULT '', "
        "created_at TEXT NOT NULL, "
        "UNIQUE(game_id, ply), FOREIGN KEY(game_id) REFERENCES games(id))",

        "CREATE TABLE IF NOT EXISTS game_reviews ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, game_id INTEGER NOT NULL UNIQUE, "
        "model TEXT NOT NULL, overview TEXT NOT NULL, turning_points TEXT NOT NULL, "
        "strengths TEXT NOT NULL, recurring_pattern TEXT NOT NULL, "
        "training_plan TEXT NOT NULL, reflection_question TEXT NOT NULL, "
        "focus_dimension TEXT NOT NULL DEFAULT '', review_evidence TEXT NOT NULL DEFAULT '', "
        "created_at TEXT NOT NULL, FOREIGN KEY(game_id) REFERENCES games(id))",

        "CREATE TABLE IF NOT EXISTS undo_events ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, game_id INTEGER NOT NULL, "
        "user_id INTEGER NOT NULL, last_kept_ply INTEGER NOT NULL, "
        "undone_plies INTEGER NOT NULL, red_move_ply INTEGER NOT NULL, "
        "actual_move TEXT NOT NULL, board_before TEXT NOT NULL, "
        "best_move TEXT, score_loss INTEGER, category TEXT, principal_variation TEXT, "
        "had_analysis INTEGER NOT NULL DEFAULT 0, requested_at TEXT NOT NULL, "
        "FOREIGN KEY(game_id) REFERENCES games(id), FOREIGN KEY(user_id) REFERENCES users(id))",

        "CREATE TABLE IF NOT EXISTS coach_chat_messages ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER NOT NULL, "
        "game_id INTEGER NOT NULL, ply INTEGER NOT NULL DEFAULT 0, "
        "role TEXT NOT NULL, content TEXT NOT NULL, created_at TEXT NOT NULL, "
        "FOREIGN KEY(user_id) REFERENCES users(id), FOREIGN KEY(game_id) REFERENCES games(id))",

        "CREATE TABLE IF NOT EXISTS coach_feedback ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER NOT NULL, "
        "game_id INTEGER NOT NULL, ply INTEGER NOT NULL, feedback TEXT NOT NULL, "
        "created_at TEXT NOT NULL, UNIQUE(user_id, game_id, ply), "
        "FOREIGN KEY(user_id) REFERENCES users(id), FOREIGN KEY(game_id) REFERENCES games(id))",

        "CREATE TABLE IF NOT EXISTS training_positions ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, source_game_id INTEGER NOT NULL, "
        "source_ply INTEGER NOT NULL, board TEXT NOT NULL, best_move TEXT NOT NULL, "
        "actual_move TEXT NOT NULL, score_loss INTEGER NOT NULL, category TEXT NOT NULL, "
        "principal_variation TEXT, theme TEXT NOT NULL, mastery INTEGER NOT NULL DEFAULT 0, "
        "next_review_at TEXT, created_at TEXT NOT NULL, "
        "UNIQUE(source_game_id, source_ply))",

        "CREATE TABLE IF NOT EXISTS training_attempts ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, training_position_id INTEGER NOT NULL, "
        "attempted_move TEXT NOT NULL, correct INTEGER NOT NULL, "
        "thinking_time_ms INTEGER NOT NULL, attempted_at TEXT NOT NULL, "
        "FOREIGN KEY(training_position_id) REFERENCES training_positions(id))",

        "CREATE TABLE IF NOT EXISTS profile_reports ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER NOT NULL, "
        "through_games INTEGER NOT NULL, summary TEXT NOT NULL, generated_at TEXT NOT NULL, "
        "UNIQUE(user_id, through_games), FOREIGN KEY(user_id) REFERENCES users(id))",

        "CREATE TABLE IF NOT EXISTS diagnosis_tags ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER NOT NULL, "
        "game_id INTEGER NOT NULL, ply INTEGER NOT NULL, tag TEXT NOT NULL, "
        "source TEXT NOT NULL, confidence REAL NOT NULL, evidence TEXT NOT NULL, "
        "created_at TEXT NOT NULL, UNIQUE(game_id, ply, tag, source))",

        "CREATE TABLE IF NOT EXISTS profile_snapshots ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER NOT NULL, "
        "through_games INTEGER NOT NULL, dimension TEXT NOT NULL, title TEXT NOT NULL, "
        "score INTEGER NOT NULL, confidence REAL NOT NULL, status TEXT NOT NULL, "
        "trend TEXT NOT NULL, evidence_count INTEGER NOT NULL, game_count INTEGER NOT NULL, "
        "hypothesis TEXT NOT NULL, recommended_training TEXT NOT NULL, "
        "training_attempts INTEGER NOT NULL DEFAULT 0, "
        "training_accuracy REAL NOT NULL DEFAULT -1, "
        "created_at TEXT NOT NULL, "
        "UNIQUE(user_id, through_games, dimension))",

        "CREATE TABLE IF NOT EXISTS training_plans ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER NOT NULL, "
        "through_games INTEGER NOT NULL, focus_dimension TEXT NOT NULL, "
        "hypothesis TEXT NOT NULL, confidence REAL NOT NULL, status TEXT NOT NULL, "
        "success_metric TEXT NOT NULL, review_after_games INTEGER NOT NULL, "
        "evaluation TEXT NOT NULL DEFAULT '', "
        "created_at TEXT NOT NULL, UNIQUE(user_id, through_games))",

        "CREATE TABLE IF NOT EXISTS training_plan_items ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, plan_id INTEGER NOT NULL, "
        "diagnosis_tag TEXT NOT NULL, title TEXT NOT NULL, target_count INTEGER NOT NULL, "
        "completed_count INTEGER NOT NULL DEFAULT 0, reason TEXT NOT NULL, "
        "review_game_id INTEGER NOT NULL DEFAULT 0, "
        "FOREIGN KEY(plan_id) REFERENCES training_plans(id))",

        "CREATE INDEX IF NOT EXISTS idx_moves_game ON moves(game_id, ply)",
        "CREATE INDEX IF NOT EXISTS idx_analyses_game ON analyses(game_id, ply)",
        "CREATE INDEX IF NOT EXISTS idx_game_reviews_game ON game_reviews(game_id)",
        "CREATE INDEX IF NOT EXISTS idx_undo_events_user ON undo_events(user_id, requested_at)",
        "CREATE INDEX IF NOT EXISTS idx_undo_events_game ON undo_events(game_id)",
        "CREATE INDEX IF NOT EXISTS idx_coach_chat_game ON coach_chat_messages(user_id, game_id, ply, id)",
        "CREATE INDEX IF NOT EXISTS idx_coach_feedback_user ON coach_feedback(user_id, feedback)",
        "CREATE INDEX IF NOT EXISTS idx_training_due ON training_positions(next_review_at, mastery)",
        "CREATE INDEX IF NOT EXISTS idx_training_attempts_position "
        "ON training_attempts(training_position_id)",
        "CREATE INDEX IF NOT EXISTS idx_diagnosis_user ON diagnosis_tags(user_id, tag)",
        "CREATE INDEX IF NOT EXISTS idx_profile_user ON profile_snapshots(user_id, through_games)",
        "CREATE INDEX IF NOT EXISTS idx_plans_user ON training_plans(user_id, through_games)",

        // Repair records produced by the previous mate-score conversion.
        "UPDATE analyses SET actual_score = best_score, score_loss = 0, category = 'excellent' "
        "WHERE actual_move = best_move AND score_loss > 0",
        "UPDATE analyses SET score_loss = MIN(30, MAX(0, best_score - actual_score)), "
        "category = 'excellent' WHERE actual_move <> best_move "
        "AND best_score > 90000 AND actual_score > 90000",
        "UPDATE analyses SET score_loss = 100, category = 'mistake' "
        "WHERE actual_move <> best_move AND best_score > 90000 "
        "AND actual_score > 500 AND actual_score <= 90000",
        "UPDATE analyses SET score_loss = 180, category = 'mistake' "
        "WHERE actual_move <> best_move AND best_score > 90000 "
        "AND actual_score > 0 AND actual_score <= 500",
        "DELETE FROM coaching WHERE EXISTS (SELECT 1 FROM analyses a "
        "WHERE a.game_id = coaching.game_id AND a.ply = coaching.ply "
        "AND (a.actual_move = a.best_move OR "
        "(a.best_score > 90000 AND a.actual_score > 0)))"
    };

    for (const QString &statement : statements) {
        QSqlQuery query(database_);
        if (!query.exec(statement)) {
            if (errorMessage) {
                *errorMessage = query.lastError().text();
            }
            return false;
        }
    }

    bool hasUserId = false;
    bool hasEndReason = false;
    QSqlQuery columns(database_);
    if (!columns.exec("PRAGMA table_info(games)")) {
        if (errorMessage) *errorMessage = columns.lastError().text();
        return false;
    }
    while (columns.next()) {
        const QString columnName = columns.value(1).toString();
        if (columnName == "user_id") {
            hasUserId = true;
        } else if (columnName == "end_reason") {
            hasEndReason = true;
        }
    }
    if (!hasUserId) {
        QSqlQuery migration(database_);
        if (!migration.exec("ALTER TABLE games ADD COLUMN user_id INTEGER NOT NULL DEFAULT 1")) {
            if (errorMessage) *errorMessage = migration.lastError().text();
            return false;
        }
    }
    if (!hasEndReason) {
        QSqlQuery migration(database_);
        if (!migration.exec(
                "ALTER TABLE games ADD COLUMN end_reason TEXT NOT NULL DEFAULT 'normal'")) {
            if (errorMessage) *errorMessage = migration.lastError().text();
            return false;
        }
    }
    auto ensureColumn = [this, errorMessage](const QString &table,
                                              const QString &column,
                                              const QString &definition) {
        QSqlQuery info(database_);
        if (!info.exec(QString("PRAGMA table_info(%1)").arg(table))) {
            if (errorMessage) *errorMessage = info.lastError().text();
            return false;
        }
        while (info.next()) {
            if (info.value(1).toString() == column) return true;
        }
        QSqlQuery migration(database_);
        if (!migration.exec(QString("ALTER TABLE %1 ADD COLUMN %2 %3")
                                .arg(table, column, definition))) {
            if (errorMessage) *errorMessage = migration.lastError().text();
            return false;
        }
        return true;
    };
    if (!ensureColumn("training_positions", "diagnosis_tag",
                      "TEXT NOT NULL DEFAULT 'unknown'")
        || !ensureColumn("training_positions", "recommendation_reason",
                         "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("training_attempts", "hint_count",
                         "INTEGER NOT NULL DEFAULT 0")
        || !ensureColumn("undo_events", "diagnosis", "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("undo_events", "evidence", "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("undo_events", "training_task", "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("undo_events", "reflection_question", "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("coaching", "weakness_tag", "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("coaching", "weakness_evidence", "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("game_reviews", "focus_dimension", "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("game_reviews", "review_evidence", "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("profile_snapshots", "training_attempts",
                         "INTEGER NOT NULL DEFAULT 0")
        || !ensureColumn("profile_snapshots", "training_accuracy",
                         "REAL NOT NULL DEFAULT -1")
        || !ensureColumn("training_plans", "evaluation", "TEXT NOT NULL DEFAULT ''")
        || !ensureColumn("training_plan_items", "review_game_id",
                         "INTEGER NOT NULL DEFAULT 0")) {
        return false;
    }
    if (!ensureColumn("analyses", "raw_principal_variation", "TEXT NOT NULL DEFAULT ''")) {
        return false;
    }
    {
        QSqlQuery reviewItems(database_);
        if (!reviewItems.exec(
                "CREATE TABLE IF NOT EXISTS review_plan_items ("
                "id INTEGER PRIMARY KEY AUTOINCREMENT, game_id INTEGER NOT NULL, "
                "seq INTEGER NOT NULL, task TEXT NOT NULL, target_count INTEGER NOT NULL, "
                "success_criteria TEXT NOT NULL, created_at TEXT NOT NULL, "
                "UNIQUE(game_id, seq), FOREIGN KEY(game_id) REFERENCES games(id))")) {
            if (errorMessage) *errorMessage = reviewItems.lastError().text();
            return false;
        }
    }
    QSqlQuery index(database_);
    if (!index.exec("CREATE INDEX IF NOT EXISTS idx_games_user ON games(user_id, id)")) {
        if (errorMessage) *errorMessage = index.lastError().text();
        return false;
    }
    return true;
}

bool GameDatabase::recordCoaching(qint64 gameId, int ply, const QString &model,
                                  const QString &diagnosis, const QString &evidence,
                                  const QString &trainingTask,
                                  const QString &reflectionQuestion,
                                  const QString &weaknessTag,
                                  const QString &weaknessEvidence,
                                  QString *errorMessage)
{
    QSqlQuery query(database_);
    query.prepare(
        "INSERT OR REPLACE INTO coaching(game_id, ply, model, diagnosis, evidence, "
        "training_task, reflection_question, weakness_tag, weakness_evidence, "
        "created_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    query.addBindValue(gameId);
    query.addBindValue(ply);
    query.addBindValue(model);
    query.addBindValue(diagnosis);
    query.addBindValue(evidence);
    query.addBindValue(trainingTask);
    query.addBindValue(reflectionQuestion);
    query.addBindValue(weaknessTag);
    query.addBindValue(weaknessEvidence);
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    if (!query.exec()) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return false;
    }
    return true;
}

bool GameDatabase::recordReviewPlanItems(
    qint64 gameId, const QVector<GameDatabase::ReviewPlanItem> &items,
    QString *errorMessage)
{
    if (gameId < 0 || items.isEmpty()) {
        return true;
    }
    const QString now = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
    for (int i = 0; i < items.size() && i < 2; ++i) {
        const ReviewPlanItem &item = items.at(i);
        if (item.task.trimmed().isEmpty()) {
            continue;
        }
        QSqlQuery query(database_);
        query.prepare(
            "INSERT OR REPLACE INTO review_plan_items(game_id, seq, task, "
            "target_count, success_criteria, created_at) VALUES(?, ?, ?, ?, ?, ?)");
        query.addBindValue(gameId);
        query.addBindValue(i + 1);
        query.addBindValue(item.task.trimmed());
        query.addBindValue(std::max(1, item.targetCount));
        query.addBindValue(item.successCriteria.trimmed());
        query.addBindValue(now);
        if (!query.exec()) {
            if (errorMessage) {
                *errorMessage = query.lastError().text();
            }
            return false;
        }
    }
    return true;
}

bool GameDatabase::recordCoachFeedback(qint64 userId, qint64 gameId, int ply,
                                       const QString &feedback, QString *errorMessage)
{
    static const QStringList allowed = {
        QStringLiteral("clear"), QStringLiteral("abstract"), QStringLiteral("variation_unclear")};
    if (!allowed.contains(feedback) || gameId < 0 || ply <= 0) {
        if (errorMessage) *errorMessage = QString::fromUtf8(u8"无效的教练反馈记录。");
        return false;
    }
    QSqlQuery query(database_);
    query.prepare(
        "INSERT INTO coach_feedback(user_id,game_id,ply,feedback,created_at) "
        "SELECT ?,?,?,?,? WHERE EXISTS(SELECT 1 FROM games WHERE id=? AND user_id=?) "
        "ON CONFLICT(user_id,game_id,ply) DO UPDATE SET feedback=excluded.feedback, "
        "created_at=excluded.created_at");
    query.addBindValue(userId);
    query.addBindValue(gameId);
    query.addBindValue(ply);
    query.addBindValue(feedback);
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    query.addBindValue(gameId);
    query.addBindValue(userId);
    if (!query.exec()) {
        if (errorMessage) *errorMessage = query.lastError().text();
        return false;
    }
    return query.numRowsAffected() > 0;
}

QString GameDatabase::moveCoachingContext(qint64 gameId, int throughPly) const
{
    auto square = [](int row, int col) {
        return QString(QChar('a' + col)) + QChar('9' - row);
    };
    QStringList movesText;
    QSqlQuery moves(database_);
    moves.prepare(
        "SELECT m.ply,m.side,m.from_row,m.from_col,m.to_row,m.to_col,m.moved_piece,"
        "COALESCE(m.captured_piece,''),COALESCE(a.best_move,''),"
        "COALESCE(a.score_loss,0),COALESCE(a.category,''),"
        "COALESCE(a.principal_variation,'') FROM moves m "
        "LEFT JOIN analyses a ON a.game_id=m.game_id AND a.ply=m.ply "
        "WHERE m.game_id=? AND m.ply<=? ORDER BY m.ply");
    moves.addBindValue(gameId);
    moves.addBindValue(std::max(0, throughPly));
    if (moves.exec()) {
        while (moves.next()) {
            const QString actual = square(moves.value(2).toInt(), moves.value(3).toInt())
                                   + square(moves.value(4).toInt(), moves.value(5).toInt());
            QString line = QString::fromUtf8(u8"%1. %2 %3 %4")
                .arg(moves.value(0).toInt())
                .arg(moves.value(1).toString() == "red" ? QString::fromUtf8(u8"红")
                                                         : QString::fromUtf8(u8"黑"))
                .arg(moves.value(6).toString(), actual);
            if (!moves.value(7).toString().isEmpty()) {
                line += QString::fromUtf8(u8" 吃") + moves.value(7).toString();
            }
            if (!moves.value(8).toString().isEmpty()) {
                line += QString::fromUtf8(u8"；引擎推荐 %1，损失 %2，%3，变化 %4")
                    .arg(moves.value(8).toString())
                    .arg(moves.value(9).toInt())
                    .arg(moves.value(10).toString(), moves.value(11).toString());
            }
            movesText.push_back(line);
        }
    }

    QStringList undoText;
    QSqlQuery undos(database_);
    undos.prepare(
        "SELECT red_move_ply,actual_move,COALESCE(best_move,''),"
        "COALESCE(score_loss,0),COALESCE(category,''),"
        "COALESCE(principal_variation,''),COALESCE(diagnosis,'') "
        "FROM undo_events WHERE game_id=? AND red_move_ply<=? ORDER BY id");
    undos.addBindValue(gameId);
    undos.addBindValue(std::max(0, throughPly));
    if (undos.exec()) {
        while (undos.next()) {
            QString line = QString::fromUtf8(
                u8"第 %1 步曾悔棋：撤销 %2；引擎推荐 %3，损失 %4，%5；变化 %6")
                .arg(undos.value(0).toInt())
                .arg(undos.value(1).toString(), undos.value(2).toString())
                .arg(undos.value(3).toInt())
                .arg(undos.value(4).toString(), undos.value(5).toString());
            if (!undos.value(6).toString().isEmpty()) {
                line += QString::fromUtf8(u8"；已有诊断：") + undos.value(6).toString();
            }
            undoText.push_back(line);
        }
    }
    return QString::fromUtf8(u8"【截至当前的正式棋谱】\n%1\n\n【此前悔棋分支（必须作为错误证据）】\n%2")
        .arg(movesText.isEmpty() ? QString::fromUtf8(u8"暂无") : movesText.join('\n'),
             undoText.isEmpty() ? QString::fromUtf8(u8"暂无") : undoText.join('\n'));
}

bool GameDatabase::buildGameReviewContext(qint64 gameId,
                                          GameReviewContext *context,
                                          QString *errorMessage) const
{
    if (!context) {
        if (errorMessage) *errorMessage = QString::fromUtf8(u8"整盘复盘上下文不能为空");
        return false;
    }

    QSqlQuery game(database_);
    game.prepare("SELECT user_id, result, end_reason FROM games WHERE id = ?");
    game.addBindValue(gameId);
    if (!game.exec() || !game.next()) {
        if (errorMessage) {
            *errorMessage = game.lastError().isValid()
                ? game.lastError().text() : QString::fromUtf8(u8"找不到对局");
        }
        return false;
    }
    const QString result = game.value(1).toString();
    if (result == "ongoing" || result == "abandoned") {
        if (errorMessage) *errorMessage = QString::fromUtf8(u8"只有已完成的有效对局才能整盘复盘");
        return false;
    }

    GameReviewContext built;
    built.gameId = gameId;
    built.userId = game.value(0).toLongLong();
    built.result = result;
    built.endReason = game.value(2).toString();

    struct PhaseData { int count = 0; int totalLoss = 0; };
    PhaseData opening, middle, ending;
    QStringList transcript;
    QSqlQuery moves(database_);
    moves.prepare(
        "SELECT m.ply, m.side, m.from_row, m.from_col, m.to_row, m.to_col, "
        "m.moved_piece, m.captured_piece, m.thinking_time_ms, "
        "a.score_loss, a.category "
        "FROM moves m LEFT JOIN analyses a ON a.game_id=m.game_id AND a.ply=m.ply "
        "WHERE m.game_id=? ORDER BY m.ply");
    moves.addBindValue(gameId);
    if (!moves.exec()) {
        if (errorMessage) *errorMessage = moves.lastError().text();
        return false;
    }
    qint64 totalRedThinkingTime = 0;
    while (moves.next()) {
        const int ply = moves.value(0).toInt();
        const QString side = moves.value(1).toString();
        auto square = [](int row, int col) {
            return QString(QChar('a' + col)) + QChar('9' - row);
        };
        const QString uci = square(moves.value(2).toInt(), moves.value(3).toInt())
                            + square(moves.value(4).toInt(), moves.value(5).toInt());
        const QString captured = moves.value(7).toString();
        const qint64 thinkingTime = moves.value(8).toLongLong();
        transcript.push_back(QString::fromUtf8(u8"%1. %2 %3 %4%5（%6 秒）")
            .arg(ply)
            .arg(side == "red" ? QString::fromUtf8(u8"红") : QString::fromUtf8(u8"黑"))
            .arg(moves.value(6).toString(), uci,
                 captured.isEmpty() ? QString() : QString::fromUtf8(u8" 吃") + captured)
            .arg(thinkingTime / 1000.0, 0, 'f', 1));
        ++built.totalMoves;
        if (side != "red") continue;
        ++built.redMoves;
        totalRedThinkingTime += thinkingTime;
        if (moves.value(9).isNull()) continue;
        const int loss = std::min(300, std::max(0, moves.value(9).toInt()));
        const QString category = moves.value(10).toString();
        ++built.analyzedMoves;
        built.averageLoss += loss;
        if (category == "mistake") ++built.mistakes;
        if (category == "blunder") ++built.blunders;
        PhaseData *phase = ply <= 20 ? &opening : (ply <= 60 ? &middle : &ending);
        ++phase->count;
        phase->totalLoss += loss;
    }
    if (built.analyzedMoves > 0) built.averageLoss /= built.analyzedMoves;
    if (built.redMoves > 0) {
        built.averageThinkingTimeMs = static_cast<double>(totalRedThinkingTime) / built.redMoves;
    }
    built.moveTranscript = transcript.join('\n');

    auto phaseText = [](const QString &name, const PhaseData &phase) {
        return phase.count == 0
            ? name + QString::fromUtf8(u8"：没有可用分析")
            : QString::fromUtf8(u8"%1：分析 %2 步，平均损失 %3")
                  .arg(name).arg(phase.count)
                  .arg(static_cast<double>(phase.totalLoss) / phase.count, 0, 'f', 1);
    };
    built.phaseSummary = QStringList{
        phaseText(QString::fromUtf8(u8"开局（1～20）"), opening),
        phaseText(QString::fromUtf8(u8"中局（21～60）"), middle),
        phaseText(QString::fromUtf8(u8"残局（61 以后）"), ending)
    }.join('\n');

    QSqlQuery moments(database_);
    moments.prepare(
        "SELECT a.ply, a.actual_move, a.best_move, a.best_score, a.actual_score, "
        "MIN(a.score_loss,300), a.category, a.principal_variation, m.board_before "
        "FROM analyses a JOIN moves m ON m.game_id=a.game_id AND m.ply=a.ply "
        "WHERE a.game_id=? AND a.score_loss>30 "
        "ORDER BY MIN(a.score_loss,300) DESC, a.ply ASC LIMIT 5");
    moments.addBindValue(gameId);
    if (!moments.exec()) {
        if (errorMessage) *errorMessage = moments.lastError().text();
        return false;
    }
    QStringList keyMoments;
    while (moments.next()) {
        keyMoments.push_back(QString::fromUtf8(
            u8"第 %1 步：实际 %2，推荐 %3，评分 %4→%5，损失 %6，等级 %7；"
            u8"推荐变化：%8；走棋前局面：%9")
            .arg(moments.value(0).toInt())
            .arg(moments.value(1).toString(), moments.value(2).toString())
            .arg(moments.value(3).toInt()).arg(moments.value(4).toInt())
            .arg(moments.value(5).toInt())
            .arg(moments.value(6).toString(), moments.value(7).toString(),
                 moments.value(8).toString()));
    }
    built.keyMoments = keyMoments.isEmpty()
        ? QString::fromUtf8(u8"没有局面损失超过 30 的关键失误。")
        : keyMoments.join('\n');

    QSqlQuery undos(database_);
    undos.prepare(
        "SELECT red_move_ply, actual_move, COALESCE(best_move,''), "
        "COALESCE(score_loss,0), COALESCE(category,''), had_analysis, "
        "COALESCE(principal_variation,''), COALESCE(diagnosis,'') "
        "FROM undo_events WHERE game_id=? ORDER BY id");
    undos.addBindValue(gameId);
    if (!undos.exec()) {
        if (errorMessage) *errorMessage = undos.lastError().text();
        return false;
    }
    QStringList undoEvidence;
    while (undos.next()) {
        if (undos.value(5).toBool()) {
            QString detail = QString::fromUtf8(
                u8"第 %1 步后主动悔棋：原着 %2，引擎推荐 %3，损失 %4，等级 %5；推荐变化：%6")
                .arg(undos.value(0).toInt())
                .arg(undos.value(1).toString(), undos.value(2).toString())
                .arg(undos.value(3).toInt())
                .arg(undos.value(4).toString())
                .arg(undos.value(6).toString());
            if (!undos.value(7).toString().isEmpty()) {
                detail += QString::fromUtf8(u8"；AI 诊断：") + undos.value(7).toString();
            }
            undoEvidence.push_back(detail);
        } else {
            undoEvidence.push_back(QString::fromUtf8(
                u8"第 %1 步后主动悔棋：原着 %2（悔棋时引擎分析尚未完成）")
                .arg(undos.value(0).toInt()).arg(undos.value(1).toString()));
        }
    }
    built.undoSummary = undoEvidence.isEmpty()
        ? QString::fromUtf8(u8"本局没有悔棋记录。") : undoEvidence.join('\n');

    QSqlQuery profile(database_);
    profile.prepare(
        "SELECT title,score,confidence,status,trend,evidence_count,game_count,hypothesis "
        "FROM profile_snapshots WHERE user_id=? AND evidence_count>0 "
        "AND through_games=(SELECT MAX(through_games) FROM profile_snapshots WHERE user_id=?) "
        "ORDER BY score ASC LIMIT 5");
    profile.addBindValue(built.userId);
    profile.addBindValue(built.userId);
    if (!profile.exec()) {
        if (errorMessage) *errorMessage = profile.lastError().text();
        return false;
    }
    QStringList profileEvidence;
    while (profile.next()) {
        profileEvidence.push_back(QString::fromUtf8(
            u8"%1：分数 %2，置信度 %3，状态 %4，趋势 %5；证据 %6 条/%7 盘；假设：%8")
            .arg(profile.value(0).toString()).arg(profile.value(1).toInt())
            .arg(profile.value(2).toDouble(), 0, 'f', 2)
            .arg(profile.value(3).toString(), profile.value(4).toString())
            .arg(profile.value(5).toInt()).arg(profile.value(6).toInt())
            .arg(profile.value(7).toString()));
    }
    built.profileSummary = profileEvidence.isEmpty()
        ? QString::fromUtf8(u8"当前画像证据不足。") : profileEvidence.join('\n');
    *context = built;
    return true;
}

bool GameDatabase::recordGameReview(const GameReview &review,
                                    QString *errorMessage)
{
    QSqlQuery query(database_);
    query.prepare(
        "INSERT OR REPLACE INTO game_reviews(game_id, model, overview, turning_points, "
        "strengths, recurring_pattern, training_plan, reflection_question, "
        "focus_dimension, review_evidence, created_at) "
        "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    query.addBindValue(review.gameId);
    query.addBindValue(review.model);
    query.addBindValue(review.overview);
    query.addBindValue(review.turningPoints);
    query.addBindValue(review.strengths);
    query.addBindValue(review.recurringPattern);
    query.addBindValue(review.trainingPlan);
    query.addBindValue(review.reflectionQuestion);
    query.addBindValue(review.focusDimension);
    query.addBindValue(review.reviewEvidence);
    query.addBindValue(review.createdAt.isEmpty()
                           ? QDateTime::currentDateTime().toString(Qt::ISODateWithMs)
                           : review.createdAt);
    if (!query.exec()) {
        if (errorMessage) *errorMessage = query.lastError().text();
        return false;
    }
    return true;
}

bool GameDatabase::hasGameReview(qint64 gameId) const
{
    QSqlQuery query(database_);
    query.prepare("SELECT 1 FROM game_reviews WHERE game_id=?");
    query.addBindValue(gameId);
    return query.exec() && query.next();
}

GameDatabase::GameReview GameDatabase::gameReview(qint64 gameId) const
{
    GameReview review;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT game_id, model, overview, turning_points, strengths, recurring_pattern, "
        "training_plan, reflection_question, created_at FROM game_reviews WHERE game_id=?");
    query.addBindValue(gameId);
    if (query.exec() && query.next()) {
        review.gameId = query.value(0).toLongLong();
        review.model = query.value(1).toString();
        review.overview = query.value(2).toString();
        review.turningPoints = query.value(3).toString();
        review.strengths = query.value(4).toString();
        review.recurringPattern = query.value(5).toString();
        review.trainingPlan = query.value(6).toString();
        review.reflectionQuestion = query.value(7).toString();
        review.createdAt = query.value(8).toString();
    }
    return review;
}

QVector<GameDatabase::User> GameDatabase::users() const
{
    QVector<User> result;
    QSqlQuery query(database_);
    if (!query.exec("SELECT id, name, created_at FROM users ORDER BY id")) {
        return result;
    }
    while (query.next()) {
        result.push_back(User{query.value(0).toLongLong(),
                              query.value(1).toString(),
                              query.value(2).toString()});
    }
    return result;
}

qint64 GameDatabase::createUser(const QString &name, QString *errorMessage)
{
    const QString cleanName = name.trimmed();
    if (cleanName.isEmpty()) {
        if (errorMessage) *errorMessage = QString::fromUtf8(u8"用户名不能为空");
        return -1;
    }
    QSqlQuery query(database_);
    query.prepare("INSERT INTO users(name, created_at) VALUES(?, ?)");
    query.addBindValue(cleanName);
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    if (!query.exec()) {
        if (errorMessage) *errorMessage = query.lastError().text();
        return -1;
    }
    return query.lastInsertId().toLongLong();
}

qint64 GameDatabase::selectedUserId() const
{
    QSqlQuery query(database_);
    if (query.exec("SELECT value FROM app_state WHERE key = 'selected_user_id'") &&
        query.next()) {
        return query.value(0).toLongLong();
    }
    return 1;
}

bool GameDatabase::setSelectedUserId(qint64 userId, QString *errorMessage)
{
    QSqlQuery check(database_);
    check.prepare("SELECT 1 FROM users WHERE id = ?");
    check.addBindValue(userId);
    if (!check.exec() || !check.next()) {
        if (errorMessage) *errorMessage = QString::fromUtf8(u8"用户不存在");
        return false;
    }
    QSqlQuery query(database_);
    query.prepare("INSERT OR REPLACE INTO app_state(key, value) "
                  "VALUES('selected_user_id', ?)");
    query.addBindValue(QString::number(userId));
    if (!query.exec()) {
        if (errorMessage) *errorMessage = query.lastError().text();
        return false;
    }
    return true;
}

int GameDatabase::generateTrainingPositions(qint64 userId, QString *errorMessage)
{
    if (!rebuildPersonalization(userId, errorMessage)) {
        return -1;
    }
    QSqlQuery query(database_);
    query.prepare(
        "INSERT OR IGNORE INTO training_positions("
        "source_game_id, source_ply, board, best_move, actual_move, score_loss, category, "
        "principal_variation, theme, diagnosis_tag, recommendation_reason, "
        "mastery, next_review_at, created_at) "
        "SELECT a.game_id, a.ply, m.board_before, a.best_move, a.actual_move, "
        "a.score_loss, a.category, a.principal_variation, "
        "CASE WHEN EXISTS (SELECT 1 FROM diagnosis_tags dm WHERE dm.game_id=a.game_id "
        "AND dm.ply=a.ply AND dm.tag='missed_mate') THEN '将杀与残局杀法' "
        "WHEN EXISTS (SELECT 1 FROM diagnosis_tags de WHERE de.game_id=a.game_id "
        "AND de.ply=a.ply AND de.tag='endgame_technique') THEN '残局技术' "
        "WHEN a.best_score > 90000 THEN '寻找将杀' "
        "WHEN a.score_loss > 200 THEN '防止严重失误' "
        "WHEN a.score_loss > 80 THEN '候选着比较' "
        "ELSE '局面优化' END, "
        "COALESCE((SELECT dt.tag FROM diagnosis_tags dt "
        "WHERE dt.game_id=a.game_id AND dt.ply=a.ply "
        "ORDER BY dt.confidence DESC, dt.id LIMIT 1),'unknown'), "
        "COALESCE((SELECT dt.evidence FROM diagnosis_tags dt "
        "WHERE dt.game_id=a.game_id AND dt.ply=a.ply ORDER BY dt.confidence DESC,dt.id LIMIT 1),"
        "'来自用户真实对局，并与当前画像重点相关'), 0, ?, ? "
        "FROM analyses a JOIN moves m ON m.game_id = a.game_id AND m.ply = a.ply "
        "JOIN games g ON g.id = a.game_id "
        "WHERE g.user_id = ? AND m.side = 'red' "
        "AND a.score_loss > 30 AND a.best_move <> ''");
    const QString now = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
    query.addBindValue(now);
    query.addBindValue(now);
    query.addBindValue(userId);
    if (!query.exec()) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return -1;
    }
    int inserted = query.numRowsAffected();

    // A reverted move is still a valid training position even after the live
    // move has been removed from the formal game record.
    QSqlQuery undoQuery(database_);
    undoQuery.prepare(
        "INSERT OR IGNORE INTO training_positions("
        "source_game_id,source_ply,board,best_move,actual_move,score_loss,category,"
        "principal_variation,theme,diagnosis_tag,recommendation_reason,mastery,"
        "next_review_at,created_at) "
        "SELECT game_id,red_move_ply,board_before,best_move,actual_move,"
        "COALESCE(score_loss,0),COALESCE(category,'mistake'),principal_variation,"
        "'悔棋后提前识别', 'undo_behavior',"
        "'来自悔棋证据：训练在落子前识别同类风险，避免事后才撤回',0,?,? "
        "FROM undo_events WHERE user_id=? AND best_move<>''");
    undoQuery.addBindValue(now);
    undoQuery.addBindValue(now);
    undoQuery.addBindValue(userId);
    if (!undoQuery.exec()) {
        if (errorMessage) *errorMessage = undoQuery.lastError().text();
        return -1;
    }
    inserted += undoQuery.numRowsAffected();

    // Generate a new red-to-move position after the engine's best move and
    // best reply. Every PV move is checked by XiangqiGame before insertion.
    QSqlQuery variationSource(database_);
    variationSource.prepare(
        "SELECT a.game_id,a.ply,m.board_before,a.raw_principal_variation,"
        "COALESCE((SELECT dt.tag FROM diagnosis_tags dt WHERE dt.game_id=a.game_id "
        "AND dt.ply=a.ply ORDER BY dt.confidence DESC,dt.id LIMIT 1),'unknown'),"
        "a.score_loss,a.category FROM analyses a "
        "JOIN moves m ON m.game_id=a.game_id AND m.ply=a.ply "
        "JOIN games g ON g.id=a.game_id WHERE g.user_id=? AND m.side='red' "
        "AND a.score_loss>30 AND a.raw_principal_variation<>'' ORDER BY "
        "CASE WHEN EXISTS (SELECT 1 FROM training_plan_items tpi "
        "WHERE tpi.diagnosis_tag=(SELECT dt.tag FROM diagnosis_tags dt "
        "WHERE dt.game_id=a.game_id AND dt.ply=a.ply "
        "ORDER BY dt.confidence DESC,dt.id LIMIT 1) AND tpi.plan_id=(SELECT id "
        "FROM training_plans WHERE user_id=? ORDER BY through_games DESC,id DESC LIMIT 1)) "
        "THEN 0 ELSE 1 END,a.score_loss DESC,a.id DESC LIMIT 20");
    variationSource.addBindValue(userId);
    variationSource.addBindValue(userId);
    if (!variationSource.exec()) {
        if (errorMessage) *errorMessage = variationSource.lastError().text();
        return -1;
    }
    while (variationSource.next()) {
        const qint64 sourceGameId = variationSource.value(0).toLongLong();
        const int sourcePly = variationSource.value(1).toInt();
        const QString board = variationSource.value(2).toString();
        const QStringList pv = variationSource.value(3).toString().split(' ', Qt::SkipEmptyParts);
        if (pv.size() < 3) continue;

        XiangqiGame variation;
        if (!variation.loadPosition(board.toStdString(), XiangqiGame::Side::Red)
            || !applyUciMove(&variation, pv.at(0))
            || !applyUciMove(&variation, pv.at(1))
            || variation.sideToMove() != XiangqiGame::Side::Red) {
            continue;
        }
        const QString answer = pv.at(2);
        const std::string variationBoard = variation.boardString();
        const QString chinesePv = PikafishAnalyzer::toChinesePrincipalVariation(
            variationBoard, XiangqiGame::Side::Red, pv.mid(2).join(' '));
        const QString tag = variationSource.value(4).toString();
        QSqlQuery insertVariation(database_);
        insertVariation.prepare(
            "INSERT OR IGNORE INTO training_positions(source_game_id,source_ply,board,"
            "best_move,actual_move,score_loss,category,principal_variation,theme,"
            "diagnosis_tag,recommendation_reason,mastery,next_review_at,created_at) "
            "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
        insertVariation.addBindValue(sourceGameId);
        insertVariation.addBindValue(kVariationPlyOffset + sourcePly);
        insertVariation.addBindValue(QString::fromStdString(variationBoard));
        insertVariation.addBindValue(answer);
        insertVariation.addBindValue(QStringLiteral(""));
        insertVariation.addBindValue(variationSource.value(5));
        insertVariation.addBindValue(variationSource.value(6));
        insertVariation.addBindValue(chinesePv);
        insertVariation.addBindValue(variationTheme(tag));
        insertVariation.addBindValue(tag);
        insertVariation.addBindValue(QString::fromUtf8(
            u8"基于你的画像弱项，从 Pikafish 主变推演出新的红方决策局面；"
            u8"局面与答案已由规则引擎逐步验证。"));
        insertVariation.addBindValue(0);
        insertVariation.addBindValue(QVariant());
        insertVariation.addBindValue(now);
        if (!insertVariation.exec()) {
            if (errorMessage) *errorMessage = insertVariation.lastError().text();
            return -1;
        }
        inserted += insertVariation.numRowsAffected();
    }
    return inserted;
}

QVector<GameDatabase::TrainingPosition> GameDatabase::dueTrainingPositions(qint64 userId,
                                                                            int limit) const
{
    QVector<TrainingPosition> positions;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT p.id, p.source_game_id, p.source_ply, p.board, p.best_move, "
        "p.actual_move, p.score_loss, p.category, p.principal_variation, p.theme, "
        "p.diagnosis_tag, p.recommendation_reason, p.mastery, "
        "COUNT(t.id), COALESCE(SUM(t.correct), 0) "
        "FROM training_positions p JOIN games g ON g.id = p.source_game_id "
        "LEFT JOIN training_attempts t "
        "ON t.training_position_id = p.id "
        "WHERE g.user_id = ? AND (p.next_review_at IS NULL OR p.next_review_at <= ?) "
        "GROUP BY p.id ORDER BY "
        "CASE WHEN p.source_ply < 0 THEN 0 "
        "WHEN p.source_ply >= 1000000 THEN 1 ELSE 2 END, "
        "CASE WHEN p.diagnosis_tag IN (SELECT diagnosis_tag FROM training_plan_items "
        "WHERE plan_id=(SELECT id FROM training_plans WHERE user_id=? "
        "ORDER BY through_games DESC, id DESC LIMIT 1)) THEN 0 ELSE 1 END, "
        "p.mastery ASC, p.score_loss DESC, p.id DESC LIMIT ?");
    query.addBindValue(userId);
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    query.addBindValue(userId);
    query.addBindValue(std::max(1, limit));
    if (!query.exec()) {
        return positions;
    }
    while (query.next()) {
        TrainingPosition position;
        position.id = query.value(0).toLongLong();
        position.sourceGameId = query.value(1).toLongLong();
        position.sourcePly = query.value(2).toLongLong();
        position.board = query.value(3).toString();
        position.bestMove = query.value(4).toString();
        position.actualMove = query.value(5).toString();
        position.scoreLoss = query.value(6).toInt();
        position.category = query.value(7).toString();
        position.principalVariation = query.value(8).toString();
        position.theme = query.value(9).toString();
        position.diagnosisTag = query.value(10).toString();
        position.recommendationReason = query.value(11).toString();
        position.mastery = query.value(12).toInt();
        position.attempts = query.value(13).toInt();
        position.correctAttempts = query.value(14).toInt();
        positions.push_back(position);
    }
    return positions;
}

QVector<GameDatabase::TrainingPosition> GameDatabase::trainingLibraryPositions(
    qint64 userId, int limit) const
{
    QVector<TrainingPosition> positions;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT p.id, p.source_game_id, p.source_ply, p.board, p.best_move, "
        "p.actual_move, p.score_loss, p.category, p.principal_variation, p.theme, "
        "p.diagnosis_tag, p.recommendation_reason, p.mastery, "
        "COUNT(t.id), COALESCE(SUM(t.correct), 0) "
        "FROM training_positions p JOIN games g ON g.id = p.source_game_id "
        "LEFT JOIN training_attempts t ON t.training_position_id = p.id "
        "WHERE g.user_id = ? GROUP BY p.id "
        "ORDER BY CASE WHEN COUNT(t.id)=0 THEN 0 ELSE 1 END, "
        "CASE WHEN p.source_ply < 0 THEN 0 WHEN p.source_ply >= 1000000 THEN 1 ELSE 2 END, "
        "p.mastery ASC, p.id DESC LIMIT ?");
    query.addBindValue(userId);
    query.addBindValue(std::max(1, limit));
    if (!query.exec()) return positions;

    while (query.next()) {
        TrainingPosition position;
        position.id = query.value(0).toLongLong();
        position.sourceGameId = query.value(1).toLongLong();
        position.sourcePly = query.value(2).toLongLong();
        position.board = query.value(3).toString();
        position.bestMove = query.value(4).toString();
        position.actualMove = query.value(5).toString();
        position.scoreLoss = query.value(6).toInt();
        position.category = query.value(7).toString();
        position.principalVariation = query.value(8).toString();
        position.theme = query.value(9).toString();
        position.diagnosisTag = query.value(10).toString();
        position.recommendationReason = query.value(11).toString();
        position.mastery = query.value(12).toInt();
        position.attempts = query.value(13).toInt();
        position.correctAttempts = query.value(14).toInt();
        positions.push_back(position);
    }
    return positions;
}

int GameDatabase::unattemptedGeneratedTrainingPositionCount(qint64 userId) const
{
    QSqlQuery query(database_);
    query.prepare(
        "SELECT COUNT(*) FROM training_positions p JOIN games g ON g.id=p.source_game_id "
        "WHERE g.user_id=? AND p.source_ply<0 AND NOT EXISTS "
        "(SELECT 1 FROM training_attempts t WHERE t.training_position_id=p.id)");
    query.addBindValue(userId);
    if (!query.exec() || !query.next()) return 0;
    return query.value(0).toInt();
}

QString GameDatabase::trainingGenerationContext(qint64 userId) const
{
    const TrainingStats stats = trainingStats(userId);
    const TrainingPlan plan = currentTrainingPlan(userId);
    QStringList dimensions;
    for (const ProfileDimension &dimension : profileDimensions(userId)) {
        if (dimension.evidenceCount == 0) continue;
        dimensions.push_back(QStringLiteral("%1：分数%2，置信度%3，趋势%4；%5")
                                 .arg(dimension.title)
                                 .arg(dimension.score)
                                 .arg(dimension.confidence, 0, 'f', 2)
                                 .arg(dimension.trend, dimension.hypothesis));
    }

    QStringList evidence;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT tag,evidence,confidence FROM diagnosis_tags WHERE user_id=? "
        "ORDER BY confidence DESC,id DESC LIMIT 3");
    query.addBindValue(userId);
    if (query.exec()) {
        while (query.next()) {
            evidence.push_back(QStringLiteral("%1（%2）：%3")
                                   .arg(query.value(0).toString())
                                   .arg(query.value(2).toDouble(), 0, 'f', 2)
                                   .arg(query.value(1).toString()));
        }
    }
    QStringList recentThemes;
    QSqlQuery themeQuery(database_);
    themeQuery.prepare(
        "SELECT theme FROM training_positions p JOIN games g ON g.id=p.source_game_id "
        "WHERE g.user_id=? AND p.source_ply<0 ORDER BY p.id DESC LIMIT 6");
    themeQuery.addBindValue(userId);
    if (themeQuery.exec()) {
        while (themeQuery.next()) recentThemes.append(themeQuery.value(0).toString());
    }
    return QString::fromUtf8(
        u8"用户画像摘要（仅用于生成一题新的专项训练，不得复述为历史棋局）：\n"
        u8"有效对局：%1；已分析着法：%2；严重失误：%3；平均损失：%4。\n"
        u8"当前计划重点：%5。\n能力维度：%6。\n近期证据：%7。\n"
        u8"最近 AI 原创题主题（必须避开重复结构）：%8。")
        .arg(stats.games)
        .arg(stats.analyzedMoves)
        .arg(stats.blunders)
        .arg(stats.averageLoss, 0, 'f', 1)
        .arg(plan.focusDimension.isEmpty() ? QString::fromUtf8(u8"证据不足时先练威胁识别")
                                            : plan.focusDimension + QStringLiteral("；") + plan.hypothesis)
        .arg(dimensions.isEmpty() ? QString::fromUtf8(u8"暂无足够维度证据")
                                  : dimensions.join(QStringLiteral("\n")))
        .arg(evidence.isEmpty() ? QString::fromUtf8(u8"暂无单步证据，题目应为基础威胁检查")
                                : evidence.join(QStringLiteral("\n")))
        .arg(recentThemes.isEmpty() ? QString::fromUtf8(u8"暂无，优先选择基础但清晰的局面")
                                    : recentThemes.join(QStringLiteral("；")));
}

qint64 GameDatabase::storeGeneratedTrainingPosition(
    qint64 userId, const QString &board, const QString &bestMove,
    const QString &principalVariation, int engineScore, const QString &theme,
    const QString &diagnosisTag, const QString &learningGoal, const QString &hint,
    QString *errorMessage)
{
    QSqlQuery duplicate(database_);
    duplicate.prepare(
        "SELECT p.id FROM training_positions p JOIN games g ON g.id=p.source_game_id "
        "WHERE g.user_id=? AND p.source_ply<0 AND p.board=? LIMIT 1");
    duplicate.addBindValue(userId);
    duplicate.addBindValue(board);
    if (duplicate.exec() && duplicate.next()) {
        return duplicate.value(0).toLongLong();
    }

    QSqlQuery source(database_);
    source.prepare("SELECT id FROM games WHERE user_id=? ORDER BY id DESC LIMIT 1");
    source.addBindValue(userId);
    if (!source.exec() || !source.next()) {
        if (errorMessage) {
            *errorMessage = QString::fromUtf8(u8"生成专项题前至少需要一盘已创建的个人对局。")
                + (source.lastError().text().isEmpty() ? QString() : QStringLiteral(" ") + source.lastError().text());
        }
        return -1;
    }

    QSqlQuery insert(database_);
    insert.prepare(
        "INSERT INTO training_positions(source_game_id,source_ply,board,best_move,actual_move,"
        "score_loss,category,principal_variation,theme,diagnosis_tag,recommendation_reason,"
        "mastery,next_review_at,created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    insert.addBindValue(source.value(0));
    insert.addBindValue(-QDateTime::currentMSecsSinceEpoch());
    insert.addBindValue(board);
    insert.addBindValue(bestMove);
    insert.addBindValue(QStringLiteral(""));
    insert.addBindValue(0);
    insert.addBindValue(QStringLiteral("ai_generated"));
    insert.addBindValue(principalVariation);
    insert.addBindValue(QString::fromUtf8(u8"AI 原创专项：") + theme.left(80));
    insert.addBindValue(diagnosisTag.left(80));
    insert.addBindValue(QString::fromUtf8(
        u8"根据你的画像生成的新局面。训练目标：%1。提示方向：%2。Pikafish 已重新验证最佳着与主变（评分 %3）。")
                            .arg(learningGoal.left(260), hint.left(180))
                            .arg(engineScore));
    insert.addBindValue(0);
    insert.addBindValue(QVariant());
    insert.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    if (!insert.exec()) {
        if (errorMessage) *errorMessage = insert.lastError().text();
        return -1;
    }
    return insert.lastInsertId().toLongLong();
}

bool GameDatabase::recordTrainingAttempt(qint64 positionId,
                                         const QString &attemptedMove,
                                         bool correct,
                                         qint64 thinkingTimeMs,
                                         QString *errorMessage)
{
    return recordTrainingAttempt(positionId, attemptedMove, correct, thinkingTimeMs,
                                 0, errorMessage);
}

bool GameDatabase::recordTrainingAttempt(qint64 positionId,
                                         const QString &attemptedMove,
                                         bool correct,
                                         qint64 thinkingTimeMs,
                                         int hintCount,
                                         QString *errorMessage)
{
    if (!database_.transaction()) {
        if (errorMessage) *errorMessage = database_.lastError().text();
        return false;
    }

    const QString now = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
    QSqlQuery insert(database_);
    insert.prepare(
        "INSERT INTO training_attempts(training_position_id, attempted_move, correct, "
        "thinking_time_ms, hint_count, attempted_at) VALUES(?, ?, ?, ?, ?, ?)");
    insert.addBindValue(positionId);
    insert.addBindValue(attemptedMove);
    insert.addBindValue(correct ? 1 : 0);
    insert.addBindValue(std::max<qint64>(0, thinkingTimeMs));
    insert.addBindValue(std::max(0, hintCount));
    insert.addBindValue(now);
    if (!insert.exec()) {
        database_.rollback();
        if (errorMessage) *errorMessage = insert.lastError().text();
        return false;
    }
    insert.finish();

    QSqlQuery masteryQuery(database_);
    masteryQuery.prepare("SELECT mastery FROM training_positions WHERE id = ?");
    masteryQuery.addBindValue(positionId);
    if (!masteryQuery.exec() || !masteryQuery.next()) {
        database_.rollback();
        if (errorMessage) *errorMessage = masteryQuery.lastError().text();
        return false;
    }
    const int oldMastery = masteryQuery.value(0).toInt();
    masteryQuery.finish();
    const int newMastery = correct && hintCount < 3 ? std::min(5, oldMastery + 1)
                                   : std::max(0, oldMastery - 1);
    int reviewDays = 0;
    if (correct) {
        static const int intervals[] = {0, 1, 3, 7, 14, 30};
        reviewDays = intervals[newMastery];
    }
    const QString nextReview = QDateTime::currentDateTime()
                                   .addDays(reviewDays)
                                   .toString(Qt::ISODateWithMs);

    QSqlQuery update(database_);
    update.prepare(
        "UPDATE training_positions SET mastery = ?, next_review_at = ? WHERE id = ?");
    update.addBindValue(newMastery);
    update.addBindValue(nextReview);
    update.addBindValue(positionId);
    if (!update.exec()) {
        database_.rollback();
        if (errorMessage) *errorMessage = update.lastError().text();
        return false;
    }
    update.finish();
    if (!database_.commit()) {
        if (errorMessage) *errorMessage = database_.lastError().text();
        return false;
    }
    return true;
}

GameDatabase::TrainingSummary GameDatabase::trainingSummary(qint64 userId) const
{
    TrainingSummary summary;
    QSqlQuery positions(database_);
    positions.prepare(
        "SELECT COUNT(*), SUM(CASE WHEN next_review_at IS NULL OR next_review_at <= ? "
        "THEN 1 ELSE 0 END) FROM training_positions p "
        "JOIN games g ON g.id = p.source_game_id WHERE g.user_id = ?");
    positions.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    positions.addBindValue(userId);
    if (positions.exec() && positions.next()) {
        summary.positions = positions.value(0).toInt();
        summary.due = positions.value(1).toInt();
    }
    QSqlQuery attempts(database_);
    attempts.prepare(
        "SELECT COUNT(*), COALESCE(SUM(t.correct), 0) FROM training_attempts t "
        "JOIN training_positions p ON p.id = t.training_position_id "
        "JOIN games g ON g.id = p.source_game_id WHERE g.user_id = ?");
    attempts.addBindValue(userId);
    if (attempts.exec() && attempts.next()) {
        summary.attempts = attempts.value(0).toInt();
        summary.correctAttempts = attempts.value(1).toInt();
    }
    return summary;
}

qint64 GameDatabase::startGame(qint64 userId, QString *errorMessage)
{
    QSqlQuery query(database_);
    query.prepare("INSERT INTO games(user_id, started_at, result) VALUES(?, ?, 'ongoing')");
    query.addBindValue(userId);
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    if (!query.exec()) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return -1;
    }
    return query.lastInsertId().toLongLong();
}

bool GameDatabase::abandonGame(qint64 gameId, QString *errorMessage)
{
    QSqlQuery query(database_);
    query.prepare("UPDATE games SET finished_at = ?, result = 'abandoned' "
                  "WHERE id = ? AND result = 'ongoing'");
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    query.addBindValue(gameId);
    if (!query.exec()) {
        if (errorMessage) *errorMessage = query.lastError().text();
        return false;
    }
    return true;
}

bool GameDatabase::recordMove(qint64 gameId, const XiangqiGame::MoveRecord &move,
                              QString *errorMessage)
{
    QSqlQuery query(database_);
    query.prepare(
        "INSERT INTO moves(game_id, ply, side, from_row, from_col, to_row, to_col, "
        "moved_piece, captured_piece, thinking_time_ms, board_before, board_after, result_after) "
        "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    query.addBindValue(gameId);
    query.addBindValue(move.ply);
    query.addBindValue(sideName(move.side));
    query.addBindValue(move.fromRow);
    query.addBindValue(move.fromCol);
    query.addBindValue(move.toRow);
    query.addBindValue(move.toCol);
    query.addBindValue(pieceCode(move.movedPiece));
    query.addBindValue(pieceCode(move.capturedPiece));
    query.addBindValue(static_cast<qlonglong>(move.thinkingTimeMs));
    query.addBindValue(QString::fromStdString(move.boardBefore));
    query.addBindValue(QString::fromStdString(move.boardAfter));
    query.addBindValue(resultName(move.resultAfter));
    if (!query.exec()) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return false;
    }
    return true;
}

bool GameDatabase::finishGame(qint64 gameId, XiangqiGame::GameResult result,
                              QString *errorMessage)
{
    return finishGame(gameId, result, QStringLiteral("normal"), errorMessage);
}

bool GameDatabase::finishGame(qint64 gameId, XiangqiGame::GameResult result,
                              const QString &endReason,
                              QString *errorMessage)
{
    QSqlQuery query(database_);
    query.prepare("UPDATE games SET finished_at = ?, result = ?, end_reason = ? WHERE id = ?");
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    query.addBindValue(resultName(result));
    query.addBindValue(endReason.trimmed().isEmpty() ? QStringLiteral("normal")
                                                     : endReason.trimmed());
    query.addBindValue(gameId);
    if (!query.exec()) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return false;
    }
    return true;
}

bool GameDatabase::truncateGame(qint64 gameId, int lastKeptPly,
                                QString *errorMessage)
{
    if (!database_.transaction()) {
        if (errorMessage) {
            *errorMessage = database_.lastError().text();
        }
        return false;
    }

    QSqlQuery reviewQuery(database_);
    reviewQuery.prepare("DELETE FROM game_reviews WHERE game_id = ?");
    reviewQuery.addBindValue(gameId);
    if (!reviewQuery.exec()) {
        database_.rollback();
        if (errorMessage) *errorMessage = reviewQuery.lastError().text();
        return false;
    }

    QSqlQuery attemptQuery(database_);
    attemptQuery.prepare(
        "DELETE FROM training_attempts WHERE training_position_id IN ("
        "SELECT id FROM training_positions WHERE source_game_id = ? AND source_ply > ?)");
    attemptQuery.addBindValue(gameId);
    attemptQuery.addBindValue(lastKeptPly);
    if (!attemptQuery.exec()) {
        database_.rollback();
        if (errorMessage) *errorMessage = attemptQuery.lastError().text();
        return false;
    }

    QSqlQuery positionQuery(database_);
    positionQuery.prepare(
        "DELETE FROM training_positions WHERE source_game_id = ? AND source_ply > ?");
    positionQuery.addBindValue(gameId);
    positionQuery.addBindValue(lastKeptPly);
    if (!positionQuery.exec()) {
        database_.rollback();
        if (errorMessage) *errorMessage = positionQuery.lastError().text();
        return false;
    }

    const QStringList tables = {"coaching", "analyses", "moves"};
    for (const QString &table : tables) {
        QSqlQuery query(database_);
        query.prepare(QString("DELETE FROM %1 WHERE game_id = ? AND ply > ?").arg(table));
        query.addBindValue(gameId);
        query.addBindValue(lastKeptPly);
        if (!query.exec()) {
            database_.rollback();
            if (errorMessage) {
                *errorMessage = query.lastError().text();
            }
            return false;
        }
    }

    QSqlQuery gameQuery(database_);
    gameQuery.prepare("UPDATE games SET finished_at = NULL, result = 'ongoing' WHERE id = ?");
    gameQuery.addBindValue(gameId);
    if (!gameQuery.exec() || !database_.commit()) {
        database_.rollback();
        if (errorMessage) {
            *errorMessage = database_.lastError().text();
        }
        return false;
    }
    return true;
}

bool GameDatabase::recordUndoEvent(qint64 gameId, int lastKeptPly, int undonePlies,
                                   QString *errorMessage)
{
    QSqlQuery source(database_);
    source.prepare(
        "SELECT g.user_id, m.ply, m.from_row, m.from_col, m.to_row, m.to_col, "
        "m.board_before, a.best_move, a.score_loss, a.category, a.principal_variation, "
        "CASE WHEN a.id IS NULL THEN 0 ELSE 1 END, "
        "COALESCE(c.diagnosis,''), COALESCE(c.evidence,''), "
        "COALESCE(c.training_task,''), COALESCE(c.reflection_question,'') "
        "FROM games g JOIN moves m ON m.game_id=g.id "
        "LEFT JOIN analyses a ON a.game_id=m.game_id AND a.ply=m.ply "
        "LEFT JOIN coaching c ON c.game_id=m.game_id AND c.ply=m.ply "
        "WHERE g.id=? AND m.side='red' AND m.ply>? "
        "ORDER BY m.ply DESC LIMIT 1");
    source.addBindValue(gameId);
    source.addBindValue(lastKeptPly);
    if (!source.exec() || !source.next()) {
        if (errorMessage) {
            *errorMessage = source.lastError().isValid()
                ? source.lastError().text()
                : QString::fromUtf8(u8"没有找到本次悔棋对应的用户着法");
        }
        return false;
    }

    auto square = [](int row, int col) {
        return QString(QChar('a' + col)) + QChar('9' - row);
    };
    const QString actualMove = square(source.value(2).toInt(), source.value(3).toInt())
                               + square(source.value(4).toInt(), source.value(5).toInt());
    QSqlQuery insert(database_);
    insert.prepare(
        "INSERT INTO undo_events(game_id, user_id, last_kept_ply, undone_plies, "
        "red_move_ply, actual_move, board_before, best_move, score_loss, category, "
        "principal_variation, had_analysis, diagnosis, evidence, training_task, "
        "reflection_question, requested_at) "
        "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    insert.addBindValue(gameId);
    insert.addBindValue(source.value(0));
    insert.addBindValue(lastKeptPly);
    insert.addBindValue(std::max(1, undonePlies));
    insert.addBindValue(source.value(1));
    insert.addBindValue(actualMove);
    insert.addBindValue(source.value(6));
    insert.addBindValue(source.value(7));
    insert.addBindValue(source.value(8));
    insert.addBindValue(source.value(9));
    insert.addBindValue(source.value(10));
    insert.addBindValue(source.value(11));
    insert.addBindValue(source.value(12));
    insert.addBindValue(source.value(13));
    insert.addBindValue(source.value(14));
    insert.addBindValue(source.value(15));
    insert.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    if (!insert.exec()) {
        if (errorMessage) *errorMessage = insert.lastError().text();
        return false;
    }
    return true;
}

QVector<GameDatabase::UndoEvent> GameDatabase::undoEvents(qint64 userId, int limit) const
{
    QVector<UndoEvent> events;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT id, game_id, user_id, last_kept_ply, undone_plies, red_move_ply, "
        "actual_move, board_before, COALESCE(best_move,''), COALESCE(score_loss,0), "
        "COALESCE(category,''), COALESCE(principal_variation,''), had_analysis, "
        "COALESCE(diagnosis,''), COALESCE(evidence,''), COALESCE(training_task,''), "
        "COALESCE(reflection_question,''), requested_at "
        "FROM undo_events WHERE user_id=? ORDER BY id DESC LIMIT ?");
    query.addBindValue(userId);
    query.addBindValue(std::max(1, limit));
    if (!query.exec()) return events;
    while (query.next()) {
        events.push_back(UndoEvent{
            query.value(0).toLongLong(), query.value(1).toLongLong(),
            query.value(2).toLongLong(), query.value(3).toInt(), query.value(4).toInt(),
            query.value(5).toInt(), query.value(6).toString(), query.value(7).toString(),
            query.value(8).toString(), query.value(9).toInt(), query.value(10).toString(),
            query.value(11).toString(), query.value(12).toBool(),
            query.value(13).toString(), query.value(14).toString(),
            query.value(15).toString(), query.value(16).toString(),
            query.value(17).toString()});
    }
    return events;
}

QVector<GameDatabase::UndoEvent> GameDatabase::gameUndoEvents(qint64 gameId) const
{
    QVector<UndoEvent> events;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT id, game_id, user_id, last_kept_ply, undone_plies, red_move_ply, "
        "actual_move, board_before, COALESCE(best_move,''), COALESCE(score_loss,0), "
        "COALESCE(category,''), COALESCE(principal_variation,''), had_analysis, "
        "COALESCE(diagnosis,''), COALESCE(evidence,''), COALESCE(training_task,''), "
        "COALESCE(reflection_question,''), requested_at "
        "FROM undo_events WHERE game_id=? ORDER BY id");
    query.addBindValue(gameId);
    if (!query.exec()) return events;
    while (query.next()) {
        events.push_back(UndoEvent{
            query.value(0).toLongLong(), query.value(1).toLongLong(),
            query.value(2).toLongLong(), query.value(3).toInt(), query.value(4).toInt(),
            query.value(5).toInt(), query.value(6).toString(), query.value(7).toString(),
            query.value(8).toString(), query.value(9).toInt(), query.value(10).toString(),
            query.value(11).toString(), query.value(12).toBool(),
            query.value(13).toString(), query.value(14).toString(),
            query.value(15).toString(), query.value(16).toString(),
            query.value(17).toString()});
    }
    return events;
}

bool GameDatabase::attachAnalysisToUndoEvent(
    qint64 gameId, int ply, const QString &actualMove, const QString &bestMove,
    int scoreLoss, const QString &category, const QString &principalVariation,
    bool *matched, QString *errorMessage)
{
    if (matched) *matched = false;
    QSqlQuery query(database_);
    query.prepare(
        "UPDATE undo_events SET best_move=?, score_loss=?, category=?, "
        "principal_variation=?, had_analysis=1 WHERE id=(SELECT id FROM undo_events "
        "WHERE game_id=? AND red_move_ply=? AND actual_move=? ORDER BY id DESC LIMIT 1)");
    query.addBindValue(bestMove);
    query.addBindValue(scoreLoss);
    query.addBindValue(category);
    query.addBindValue(principalVariation);
    query.addBindValue(gameId);
    query.addBindValue(ply);
    query.addBindValue(actualMove);
    if (!query.exec()) {
        if (errorMessage) *errorMessage = query.lastError().text();
        return false;
    }
    if (matched) *matched = query.numRowsAffected() > 0;
    return true;
}

bool GameDatabase::attachCoachingToUndoEvent(
    qint64 gameId, int ply, const QString &actualMove, const QString &diagnosis,
    const QString &evidence, const QString &trainingTask,
    const QString &reflectionQuestion, bool *matched, QString *errorMessage)
{
    if (matched) *matched = false;
    QSqlQuery query(database_);
    query.prepare(
        "UPDATE undo_events SET diagnosis=?, evidence=?, training_task=?, "
        "reflection_question=? WHERE id=(SELECT id FROM undo_events WHERE game_id=? "
        "AND red_move_ply=? AND actual_move=? ORDER BY id DESC LIMIT 1)");
    query.addBindValue(diagnosis);
    query.addBindValue(evidence);
    query.addBindValue(trainingTask);
    query.addBindValue(reflectionQuestion);
    query.addBindValue(gameId);
    query.addBindValue(ply);
    query.addBindValue(actualMove);
    if (!query.exec()) {
        if (errorMessage) *errorMessage = query.lastError().text();
        return false;
    }
    if (matched) *matched = query.numRowsAffected() > 0;
    return true;
}

bool GameDatabase::recordAnalysis(qint64 gameId, int ply, const QString &actualMove,
                                  const QString &bestMove, int bestScore, int actualScore,
                                  int scoreLoss, const QString &category,
                                  const QString &principalVariation,
                                  QString *errorMessage)
{
    return recordAnalysis(gameId, ply, actualMove, bestMove, bestScore, actualScore,
                          scoreLoss, category, principalVariation, QString(), errorMessage);
}

bool GameDatabase::recordAnalysis(qint64 gameId, int ply, const QString &actualMove,
                                  const QString &bestMove, int bestScore, int actualScore,
                                  int scoreLoss, const QString &category,
                                  const QString &principalVariation,
                                  const QString &rawPrincipalVariation,
                                  QString *errorMessage)
{
    QSqlQuery query(database_);
    query.prepare(
        "INSERT OR REPLACE INTO analyses(game_id, ply, actual_move, best_move, best_score, "
        "actual_score, score_loss, category, principal_variation, raw_principal_variation, "
        "analyzed_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    query.addBindValue(gameId);
    query.addBindValue(ply);
    query.addBindValue(actualMove);
    query.addBindValue(bestMove);
    query.addBindValue(bestScore);
    query.addBindValue(actualScore);
    query.addBindValue(scoreLoss);
    query.addBindValue(category);
    query.addBindValue(principalVariation);
    query.addBindValue(rawPrincipalVariation);
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    if (!query.exec()) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return false;
    }
    return true;
}

GameDatabase::TrainingStats GameDatabase::trainingStats(qint64 userId) const
{
    TrainingStats stats;
    QSqlQuery gameQuery(database_);
    gameQuery.prepare("SELECT COUNT(*) FROM games WHERE user_id = ? "
                      "AND result NOT IN ('ongoing', 'abandoned')");
    gameQuery.addBindValue(userId);
    if (gameQuery.exec() && gameQuery.next()) {
        stats.games = gameQuery.value(0).toInt();
    }

    QSqlQuery query(database_);
    query.prepare(
        "SELECT COUNT(*), COALESCE(AVG(MIN(a.score_loss, 300)), 0), "
        "SUM(CASE WHEN a.category = 'excellent' THEN 1 ELSE 0 END), "
        "SUM(CASE WHEN a.category = 'inaccuracy' THEN 1 ELSE 0 END), "
        "SUM(CASE WHEN a.category = 'mistake' THEN 1 ELSE 0 END), "
        "SUM(CASE WHEN a.category = 'blunder' THEN 1 ELSE 0 END) "
        "FROM analyses a JOIN moves m ON m.game_id = a.game_id AND m.ply = a.ply "
        "JOIN games g ON g.id = a.game_id WHERE g.user_id = ? AND m.side = 'red'");
    query.addBindValue(userId);
    if (query.exec() && query.next()) {
        stats.analyzedMoves = query.value(0).toInt();
        stats.averageLoss = query.value(1).toDouble();
        stats.excellentMoves = query.value(2).toInt();
        stats.inaccuracies = query.value(3).toInt();
        stats.mistakes = query.value(4).toInt();
        stats.blunders = query.value(5).toInt();
    }
    QSqlQuery coachingQuery(database_);
    coachingQuery.prepare(
        "SELECT COUNT(*) FROM coaching c JOIN games g ON g.id = c.game_id "
        "WHERE g.user_id = ?");
    coachingQuery.addBindValue(userId);
    if (coachingQuery.exec() && coachingQuery.next()) {
        stats.coachedMoves = coachingQuery.value(0).toInt();
    }
    QSqlQuery undoQuery(database_);
    undoQuery.prepare(
        "SELECT COUNT(*), COALESCE(SUM(had_analysis),0), "
        "COALESCE(SUM(CASE WHEN category='inaccuracy' THEN 1 ELSE 0 END),0), "
        "COALESCE(SUM(CASE WHEN category='blunder' THEN 1 ELSE 0 END),0), "
        "COALESCE(SUM(CASE WHEN category='mistake' THEN 1 ELSE 0 END),0), "
        "COALESCE(SUM(CASE WHEN category NOT IN ('inaccuracy','mistake','blunder') "
        "OR category IS NULL OR category='' THEN 1 ELSE 0 END),0) "
        "FROM undo_events WHERE user_id=?");
    undoQuery.addBindValue(userId);
    if (undoQuery.exec() && undoQuery.next()) {
        stats.undoEvents = undoQuery.value(0).toInt();
        stats.analyzedUndoEvents = undoQuery.value(1).toInt();
        const int undoInaccuracies = undoQuery.value(2).toInt();
        const int undoBlunders = undoQuery.value(3).toInt();
        const int undoMistakes = undoQuery.value(4).toInt();
        const int undoUnclassified = undoQuery.value(5).toInt();
        stats.inaccuracies += undoInaccuracies;
        stats.mistakes += undoMistakes + undoUnclassified;
        stats.blunders += undoBlunders;
        stats.blunderUndoEvents = undoMistakes + undoBlunders;
    }
    return stats;
}

GameDatabase::UserProfile GameDatabase::userProfile(qint64 userId) const
{
    UserProfile profile;
    QSqlQuery games(database_);
    games.prepare(
        "SELECT COUNT(*), "
        "COALESCE(SUM(CASE WHEN result='red_wins' THEN 1 ELSE 0 END),0), "
        "COALESCE(SUM(CASE WHEN result='black_wins' THEN 1 ELSE 0 END),0), "
        "COALESCE(SUM(CASE WHEN result='draw' THEN 1 ELSE 0 END),0) "
        "FROM games WHERE user_id=? AND result NOT IN ('ongoing','abandoned')");
    games.addBindValue(userId);
    if (games.exec() && games.next()) {
        profile.completedGames = games.value(0).toInt();
        profile.wins = games.value(1).toInt();
        profile.losses = games.value(2).toInt();
        profile.draws = games.value(3).toInt();
    }

    QSqlQuery analysis(database_);
    analysis.prepare(
        "SELECT COUNT(*), COALESCE(AVG(MIN(a.score_loss,300)),0), "
        "COALESCE(SUM(CASE WHEN a.category='blunder' THEN 1 ELSE 0 END),0), "
        "COALESCE(AVG(m.thinking_time_ms),0), "
        "COALESCE(SUM(CASE WHEN a.category='mistake' THEN 1 ELSE 0 END),0), "
        "COALESCE(SUM(CASE WHEN a.category='inaccuracy' THEN 1 ELSE 0 END),0) "
        "FROM analyses a JOIN moves m ON m.game_id=a.game_id AND m.ply=a.ply "
        "JOIN games g ON g.id=a.game_id WHERE g.user_id=? AND m.side='red'");
    analysis.addBindValue(userId);
    int mistakes = 0;
    int inaccuracies = 0;
    if (analysis.exec() && analysis.next()) {
        profile.analyzedMoves = analysis.value(0).toInt();
        profile.averageLoss = analysis.value(1).toDouble();
        profile.blunders = analysis.value(2).toInt();
        profile.averageThinkingTimeMs = analysis.value(3).toDouble();
        mistakes = analysis.value(4).toInt();
        inaccuracies = analysis.value(5).toInt();
    }

    const TrainingSummary training = trainingSummary(userId);
    profile.trainingAttempts = training.attempts;
    profile.trainingCorrect = training.correctAttempts;
    const TrainingStats stats = trainingStats(userId);
    profile.undoEvents = stats.undoEvents;
    profile.blunderUndoEvents = stats.blunderUndoEvents;
    if (profile.blunderUndoEvents > 0) {
        profile.mainWeakness = QString::fromUtf8(
            u8"重点复查曾经悔掉的失误着法：悔棋说明你已经察觉问题，下一步要把这种察觉提前到落子之前");
    } else if (profile.blunders > 0) {
        profile.mainWeakness = QString::fromUtf8(u8"减少严重失误，落子前检查对方的将军、吃子和直接威胁");
    } else if (mistakes > inaccuracies) {
        profile.mainWeakness = QString::fromUtf8(u8"加强候选着比较，至少计算两个可选方案");
    } else if (profile.analyzedMoves > 0) {
        profile.mainWeakness = QString::fromUtf8(u8"提高局面优化能力，并保持稳定思考节奏");
    } else {
        profile.mainWeakness = QString::fromUtf8(u8"数据不足，请先完成更多有效对局");
    }
    return profile;
}

GameDatabase::ProfileReport GameDatabase::generateMilestoneReport(
    qint64 userId, bool *created, QString *errorMessage)
{
    if (created) *created = false;
    ProfileReport report;

    QSqlQuery countQuery(database_);
    countQuery.prepare("SELECT COUNT(*) FROM games WHERE user_id=? "
                       "AND result NOT IN ('ongoing','abandoned')");
    countQuery.addBindValue(userId);
    if (!countQuery.exec() || !countQuery.next()) {
        if (errorMessage) *errorMessage = countQuery.lastError().text();
        return report;
    }
    const int completed = countQuery.value(0).toInt();
    const int milestone = (completed / 10) * 10;
    if (milestone < 10) {
        return report;
    }

    QSqlQuery existing(database_);
    existing.prepare("SELECT id, summary, generated_at FROM profile_reports "
                     "WHERE user_id=? AND through_games=?");
    existing.addBindValue(userId);
    existing.addBindValue(milestone);
    if (existing.exec() && existing.next()) {
        report.id = existing.value(0).toLongLong();
        report.userId = userId;
        report.throughGames = milestone;
        report.summary = existing.value(1).toString();
        report.generatedAt = existing.value(2).toString();
        return report;
    }

    const int offset = milestone - 10;
    QSqlQuery games(database_);
    games.prepare(
        "SELECT COALESCE(SUM(result='red_wins'),0), "
        "COALESCE(SUM(result='black_wins'),0), COALESCE(SUM(result='draw'),0) "
        "FROM (SELECT result FROM games WHERE user_id=? "
        "AND result NOT IN ('ongoing','abandoned') ORDER BY id LIMIT 10 OFFSET ?)");
    games.addBindValue(userId);
    games.addBindValue(offset);
    int wins = 0, losses = 0, draws = 0;
    if (games.exec() && games.next()) {
        wins = games.value(0).toInt();
        losses = games.value(1).toInt();
        draws = games.value(2).toInt();
    }

    QSqlQuery analysis(database_);
    analysis.prepare(
        "SELECT COUNT(*), COALESCE(AVG(MIN(a.score_loss,300)),0), "
        "COALESCE(SUM(a.category='blunder'),0), "
        "COALESCE(SUM(a.category='mistake'),0), "
        "COALESCE(AVG(m.thinking_time_ms),0) "
        "FROM analyses a JOIN moves m ON m.game_id=a.game_id AND m.ply=a.ply "
        "WHERE m.side='red' AND a.game_id IN (SELECT id FROM games WHERE user_id=? "
        "AND result NOT IN ('ongoing','abandoned') ORDER BY id LIMIT 10 OFFSET ?)");
    analysis.addBindValue(userId);
    analysis.addBindValue(offset);
    int analyzed = 0, blunders = 0, mistakes = 0;
    double averageLoss = 0.0, averageTime = 0.0;
    if (analysis.exec() && analysis.next()) {
        analyzed = analysis.value(0).toInt();
        averageLoss = analysis.value(1).toDouble();
        blunders = analysis.value(2).toInt();
        mistakes = analysis.value(3).toInt();
        averageTime = analysis.value(4).toDouble();
    }

    QString advice;
    if (blunders >= 3) {
        advice = QString::fromUtf8(u8"下一阶段重点减少严重失误：每次落子前固定检查对方的将军、吃子和直接威胁。手动完成个人错题中的“防止严重失误”训练。");
    } else if (mistakes >= 4) {
        advice = QString::fromUtf8(u8"严重失误已经得到控制，下一阶段应加强候选着比较。每步至少列出两个候选着，再比较对方最强回应。");
    } else if (analyzed > 0 && averageTime < 3000.0) {
        advice = QString::fromUtf8(u8"平均思考时间偏短。建议建立稳定的落子检查流程，避免仅凭第一感觉行动。");
    } else {
        advice = QString::fromUtf8(u8"当前发挥较稳定。继续完成间隔复习，并重点训练局面优化和连续计算能力。");
    }

    const TrainingSummary training = trainingSummary(userId);
    const double accuracy = training.attempts > 0
                                ? 100.0 * training.correctAttempts / training.attempts : 0.0;
    report.userId = userId;
    report.throughGames = milestone;
    report.generatedAt = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
    report.summary = QString::fromUtf8(
        u8"第 %1 盘阶段总结\n\n最近十盘：%2 胜、%3 负、%4 和。\n"
        u8"共分析 %5 个红方走法，平均局面损失 %6；明显失误 %7 次，严重失误 %8 次。\n"
        u8"平均每步思考 %9 秒。专项训练累计正确率 %10%。\n\n训练建议：%11")
        .arg(milestone).arg(wins).arg(losses).arg(draws).arg(analyzed)
        .arg(averageLoss, 0, 'f', 1).arg(mistakes).arg(blunders)
        .arg(averageTime / 1000.0, 0, 'f', 1).arg(accuracy, 0, 'f', 1).arg(advice);
    const TrainingPlan plan = currentTrainingPlan(userId);
    if (plan.id >= 0) {
        report.summary += QString::fromUtf8(
            u8"\n\n当前画像诊断假设：%1（置信度 %2）。\n检验标准：%3")
            .arg(plan.hypothesis).arg(plan.confidence, 0, 'f', 2)
            .arg(plan.successMetric);
    }

    QSqlQuery insert(database_);
    insert.prepare("INSERT INTO profile_reports(user_id, through_games, summary, generated_at) "
                   "VALUES(?, ?, ?, ?)");
    insert.addBindValue(userId);
    insert.addBindValue(milestone);
    insert.addBindValue(report.summary);
    insert.addBindValue(report.generatedAt);
    if (!insert.exec()) {
        if (errorMessage) *errorMessage = insert.lastError().text();
        return ProfileReport{};
    }
    report.id = insert.lastInsertId().toLongLong();
    if (created) *created = true;
    return report;
}

QVector<GameDatabase::ProfileReport> GameDatabase::profileReports(qint64 userId) const
{
    QVector<ProfileReport> reports;
    QSqlQuery query(database_);
    query.prepare("SELECT id, through_games, summary, generated_at FROM profile_reports "
                  "WHERE user_id=? ORDER BY through_games DESC");
    query.addBindValue(userId);
    if (!query.exec()) return reports;
    while (query.next()) {
        ProfileReport report;
        report.id = query.value(0).toLongLong();
        report.userId = userId;
        report.throughGames = query.value(1).toInt();
        report.summary = query.value(2).toString();
        report.generatedAt = query.value(3).toString();
        reports.push_back(report);
    }
    return reports;
}

QVector<GameDatabase::GamePerformance> GameDatabase::recentGamePerformance(
    qint64 userId, int limit) const
{
    QVector<GamePerformance> performance;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT g.id, g.result, COALESCE(AVG(MIN(a.score_loss,300)),0), "
        "COALESCE(SUM(CASE WHEN a.category='blunder' THEN 1 ELSE 0 END),0) "
        "FROM games g LEFT JOIN analyses a ON a.game_id=g.id "
        "WHERE g.user_id=? AND g.result NOT IN ('ongoing','abandoned') "
        "GROUP BY g.id ORDER BY g.id DESC LIMIT ?");
    query.addBindValue(userId);
    query.addBindValue(std::max(1, limit));
    if (!query.exec()) {
        return performance;
    }
    while (query.next()) {
        performance.push_back(GamePerformance{
            query.value(0).toLongLong(), query.value(1).toString(),
            query.value(2).toDouble(), query.value(3).toInt()});
    }
    std::reverse(performance.begin(), performance.end());
    return performance;
}

QVector<GameDatabase::GameSummary> GameDatabase::completedGames(qint64 userId,
                                                                 int limit) const
{
    QVector<GameSummary> games;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT g.id, (SELECT COUNT(*) FROM games g2 WHERE g2.user_id=g.user_id "
        "AND g2.result NOT IN ('ongoing','abandoned') AND g2.id<=g.id), "
        "g.started_at, COALESCE(g.finished_at,''), g.result, g.end_reason, "
        "COUNT(m.id), CASE WHEN r.id IS NULL THEN 0 ELSE 1 END "
        "FROM games g LEFT JOIN moves m ON m.game_id=g.id "
        "LEFT JOIN game_reviews r ON r.game_id=g.id "
        "WHERE g.user_id=? AND g.result NOT IN ('ongoing','abandoned') "
        "GROUP BY g.id ORDER BY g.id DESC LIMIT ?");
    query.addBindValue(userId);
    query.addBindValue(std::max(1, limit));
    if (!query.exec()) return games;
    while (query.next()) {
        games.push_back(GameSummary{
            query.value(0).toLongLong(), query.value(1).toInt(),
            query.value(2).toString(), query.value(3).toString(),
            query.value(4).toString(), query.value(5).toString(),
            query.value(6).toInt(), query.value(7).toBool()});
    }
    return games;
}

QVector<GameDatabase::RecordedMove> GameDatabase::recordedMoves(qint64 gameId) const
{
    QVector<RecordedMove> moves;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT m.ply, m.side, m.from_row, m.from_col, m.to_row, m.to_col, "
        "m.moved_piece, COALESCE(m.captured_piece,''), m.thinking_time_ms, "
        "m.board_before, m.board_after, COALESCE(a.best_move,''), "
        "COALESCE(a.best_score,0), COALESCE(a.actual_score,0), "
        "COALESCE(a.score_loss,0), COALESCE(a.category,''), "
        "COALESCE(a.principal_variation,''), COALESCE(c.diagnosis,''), "
        "COALESCE(c.evidence,''), COALESCE(c.training_task,''), "
        "COALESCE(c.reflection_question,''), CASE WHEN a.id IS NULL THEN 0 ELSE 1 END "
        "FROM moves m LEFT JOIN analyses a ON a.game_id=m.game_id AND a.ply=m.ply "
        "LEFT JOIN coaching c ON c.game_id=m.game_id AND c.ply=m.ply "
        "WHERE m.game_id=? ORDER BY m.ply");
    query.addBindValue(gameId);
    if (!query.exec()) return moves;
    auto square = [](int row, int col) {
        return QString(QChar('a' + col)) + QChar('9' - row);
    };
    while (query.next()) {
        RecordedMove move;
        move.ply = query.value(0).toInt();
        move.side = query.value(1).toString();
        move.fromRow = query.value(2).toInt();
        move.fromCol = query.value(3).toInt();
        move.toRow = query.value(4).toInt();
        move.toCol = query.value(5).toInt();
        move.movedPiece = query.value(6).toString();
        move.capturedPiece = query.value(7).toString();
        move.thinkingTimeMs = query.value(8).toLongLong();
        move.boardBefore = query.value(9).toString();
        move.boardAfter = query.value(10).toString();
        move.actualMove = square(move.fromRow, move.fromCol)
                          + square(move.toRow, move.toCol);
        move.bestMove = query.value(11).toString();
        move.bestScore = query.value(12).toInt();
        move.actualScore = query.value(13).toInt();
        move.scoreLoss = query.value(14).toInt();
        move.category = query.value(15).toString();
        move.principalVariation = query.value(16).toString();
        move.diagnosis = query.value(17).toString();
        move.evidence = query.value(18).toString();
        move.trainingTask = query.value(19).toString();
        move.reflectionQuestion = query.value(20).toString();
        move.hasAnalysis = query.value(21).toBool();
        moves.push_back(move);
    }
    return moves;
}

bool GameDatabase::recordChatMessage(qint64 userId, qint64 gameId, int ply,
                                     const QString &role, const QString &content,
                                     QString *errorMessage)
{
    const QString normalizedRole = role == "assistant" ? "assistant" : "user";
    if (content.trimmed().isEmpty()) return true;
    QSqlQuery query(database_);
    query.prepare(
        "INSERT INTO coach_chat_messages(user_id,game_id,ply,role,content,created_at) "
        "SELECT ?,?,?,?,?,? WHERE EXISTS(SELECT 1 FROM games WHERE id=? AND user_id=?)");
    query.addBindValue(userId);
    query.addBindValue(gameId);
    query.addBindValue(std::max(0, ply));
    query.addBindValue(normalizedRole);
    query.addBindValue(content.trimmed());
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    query.addBindValue(gameId);
    query.addBindValue(userId);
    if (!query.exec()) {
        if (errorMessage) *errorMessage = query.lastError().text();
        return false;
    }
    return true;
}

QVector<GameDatabase::ChatMessage> GameDatabase::chatMessages(
    qint64 userId, qint64 gameId, int ply) const
{
    QVector<ChatMessage> messages;
    QSqlQuery query(database_);
    QString sql = "SELECT id,game_id,ply,role,content,created_at "
                  "FROM coach_chat_messages WHERE user_id=? AND game_id=?";
    if (ply >= 0) sql += " AND ply=?";
    sql += " ORDER BY id";
    query.prepare(sql);
    query.addBindValue(userId);
    query.addBindValue(gameId);
    if (ply >= 0) query.addBindValue(ply);
    if (!query.exec()) return messages;
    while (query.next()) {
        messages.push_back(ChatMessage{
            query.value(0).toLongLong(), query.value(1).toLongLong(),
            query.value(2).toInt(), query.value(3).toString(),
            query.value(4).toString(), query.value(5).toString()});
    }
    return messages;
}

bool GameDatabase::deleteCompletedGame(qint64 userId, qint64 gameId,
                                       QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    QSqlQuery ownership(database_);
    ownership.prepare("SELECT result FROM games WHERE id=? AND user_id=?");
    ownership.addBindValue(gameId);
    ownership.addBindValue(userId);
    if (!ownership.exec() || !ownership.next()) {
        if (errorMessage) {
            *errorMessage = ownership.lastError().isValid()
                ? ownership.lastError().text()
                : QString::fromUtf8(u8"找不到属于当前用户的这盘对局");
        }
        return false;
    }
    if (ownership.value(0).toString() == "ongoing") {
        if (errorMessage) *errorMessage = QString::fromUtf8(u8"正在进行的对局不能删除");
        return false;
    }
    if (!database_.transaction()) {
        if (errorMessage) *errorMessage = database_.lastError().text();
        return false;
    }
    auto execute = [this, errorMessage](const QString &sql,
                                        const QVariantList &values) {
        QSqlQuery query(database_);
        query.prepare(sql);
        for (const QVariant &value : values) query.addBindValue(value);
        if (query.exec()) return true;
        database_.rollback();
        if (errorMessage) *errorMessage = query.lastError().text();
        return false;
    };
    const QVariantList gameValue{gameId};
    if (!execute(
            "DELETE FROM training_attempts WHERE training_position_id IN ("
            "SELECT id FROM training_positions WHERE source_game_id=?)", gameValue)
        || !execute("DELETE FROM training_positions WHERE source_game_id=?", gameValue)
        || !execute("DELETE FROM diagnosis_tags WHERE game_id=?", gameValue)
        || !execute("DELETE FROM undo_events WHERE game_id=?", gameValue)
        || !execute("DELETE FROM game_reviews WHERE game_id=?", gameValue)
        || !execute("DELETE FROM coach_chat_messages WHERE game_id=?", gameValue)
        || !execute("DELETE FROM coach_feedback WHERE game_id=?", gameValue)
        || !execute("DELETE FROM coaching WHERE game_id=?", gameValue)
        || !execute("DELETE FROM analyses WHERE game_id=?", gameValue)
        || !execute("DELETE FROM moves WHERE game_id=?", gameValue)
        || !execute(
            "DELETE FROM training_plan_items WHERE plan_id IN ("
            "SELECT id FROM training_plans WHERE user_id=?)", QVariantList{userId})
        || !execute("DELETE FROM training_plans WHERE user_id=?", QVariantList{userId})
        || !execute("DELETE FROM profile_snapshots WHERE user_id=?", QVariantList{userId})
        || !execute("DELETE FROM profile_reports WHERE user_id=?", QVariantList{userId})
        || !execute("DELETE FROM games WHERE id=? AND user_id=?",
                    QVariantList{gameId, userId})) {
        return false;
    }
    if (!database_.commit()) {
        database_.rollback();
        if (errorMessage) *errorMessage = database_.lastError().text();
        return false;
    }

    QString rebuildError;
    if (!rebuildPersonalization(userId, &rebuildError) && errorMessage) {
        *errorMessage = QString::fromUtf8(
            u8"对局已删除，但个人画像重新计算失败：") + rebuildError;
    }
    return true;
}

bool GameDatabase::rebuildPersonalization(qint64 userId, QString *errorMessage)
{
    if (!database_.transaction()) {
        if (errorMessage) *errorMessage = database_.lastError().text();
        return false;
    }
    auto fail = [this, errorMessage](const QSqlQuery &query) {
        database_.rollback();
        if (errorMessage) *errorMessage = query.lastError().text();
        return false;
    };

    QSqlQuery clear(database_);
    clear.prepare("DELETE FROM diagnosis_tags WHERE user_id=? "
                  "AND source IN ('local_rule','undo_behavior')");
    clear.addBindValue(userId);
    if (!clear.exec()) return fail(clear);

    struct Rule {
        const char *tag;
        const char *condition;
        double confidence;
        const char *evidence;
    };
    const Rule rules[] = {
        {"missed_mate", "a.best_score>90000 AND a.actual_score<=90000", 0.95,
         "引擎在落子前发现强制杀法，但实际着没有保持该结果"},
        {"time_management", "a.score_loss>80 AND m.thinking_time_ms<3000", 0.82,
         "明显损失发生在思考时间少于三秒时"},
        {"poor_development", "a.score_loss>80 AND a.ply<=20", 0.70,
         "开局二十步内出现明显局面损失"},
        {"endgame_technique", "a.score_loss>80 AND a.ply>60", 0.72,
         "六十步后的残局阶段出现明显局面损失"},
        {"missed_threat", "a.score_loss>150 AND a.actual_score < -300", 0.68,
         "落子后评价进入明显劣势，可能遗漏了对方的直接威胁"},
        {"calculation_depth", "a.score_loss>200", 0.75,
         "实际着与最佳着差距超过二百分，需要检查连续计算"},
        {"candidate_moves", "a.score_loss>80", 0.72,
         "实际着与候选最佳着存在明显差距，需要比较至少两个候选着"}
    };
    const QString now = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
    for (const Rule &rule : rules) {
        QSqlQuery insert(database_);
        insert.prepare(QString(
            "INSERT OR IGNORE INTO diagnosis_tags(user_id,game_id,ply,tag,source,"
            "confidence,evidence,created_at) "
            "SELECT g.user_id,a.game_id,a.ply,?,'local_rule',?,?,? "
            "FROM analyses a JOIN moves m ON m.game_id=a.game_id AND m.ply=a.ply "
            "JOIN games g ON g.id=a.game_id WHERE g.user_id=? AND m.side='red' AND %1")
            .arg(QString::fromLatin1(rule.condition)));
        insert.addBindValue(QString::fromLatin1(rule.tag));
        insert.addBindValue(rule.confidence);
        insert.addBindValue(QString::fromUtf8(rule.evidence));
        insert.addBindValue(now);
        insert.addBindValue(userId);
        if (!insert.exec()) return fail(insert);
    }

    QSqlQuery undoTags(database_);
    undoTags.prepare(
        "INSERT OR IGNORE INTO diagnosis_tags(user_id,game_id,ply,tag,source,confidence,"
        "evidence,created_at) SELECT user_id,game_id,red_move_ply,'candidate_moves',"
        "'undo_behavior',0.88,'用户落子后主动撤回，说明问题是在落子后才被察觉',? "
        "FROM undo_events WHERE user_id=?");
    undoTags.addBindValue(now);
    undoTags.addBindValue(userId);
    if (!undoTags.exec()) return fail(undoTags);

    // AI 教练标注的弱点重新推导进画像（低置信度补充证据，本地规则保持权威）。
    QSqlQuery clearAi(database_);
    clearAi.prepare("DELETE FROM diagnosis_tags WHERE user_id=? "
                    "AND source IN ('ai_coach','ai_review')");
    clearAi.addBindValue(userId);
    if (!clearAi.exec()) return fail(clearAi);

    QSqlQuery aiCoachTags(database_);
    aiCoachTags.prepare(
        "INSERT OR IGNORE INTO diagnosis_tags(user_id,game_id,ply,tag,source,confidence,"
        "evidence,created_at) "
        "SELECT g.user_id,c.game_id,c.ply,c.weakness_tag,'ai_coach',0.60,"
        "COALESCE(NULLIF(c.weakness_evidence,''),'AI 教练根据引擎变化标注'),? "
        "FROM coaching c JOIN games g ON g.id=c.game_id "
        "JOIN analyses a ON a.game_id=c.game_id AND a.ply=c.ply "
        "WHERE g.user_id=? AND a.score_loss>30 AND c.weakness_tag IN "
        "('missed_mate','time_management','poor_development','endgame_technique',"
        "'missed_threat','calculation_depth','candidate_moves')");
    aiCoachTags.addBindValue(now);
    aiCoachTags.addBindValue(userId);
    if (!aiCoachTags.exec()) return fail(aiCoachTags);

    QSqlQuery aiReviewTags(database_);
    aiReviewTags.prepare(
        "INSERT OR IGNORE INTO diagnosis_tags(user_id,game_id,ply,tag,source,confidence,"
        "evidence,created_at) "
        "SELECT g.user_id,r.game_id,0,r.focus_dimension,'ai_review',0.55,"
        "COALESCE(NULLIF(r.review_evidence,''),'整盘复盘教练标注本局最应训练的维度'),? "
        "FROM game_reviews r JOIN games g ON g.id=r.game_id "
        "WHERE g.user_id=? AND r.focus_dimension IN "
        "('missed_mate','time_management','poor_development','endgame_technique',"
        "'missed_threat','calculation_depth','candidate_moves')");
    aiReviewTags.addBindValue(now);
    aiReviewTags.addBindValue(userId);
    if (!aiReviewTags.exec()) return fail(aiReviewTags);

    QSqlQuery updatePositions(database_);
    updatePositions.prepare(
        "UPDATE training_positions SET diagnosis_tag=COALESCE((SELECT dt.tag "
        "FROM diagnosis_tags dt WHERE dt.game_id=training_positions.source_game_id "
        "AND dt.ply=training_positions.source_ply "
        "ORDER BY dt.confidence DESC,dt.id LIMIT 1),'unknown'), "
        "recommendation_reason='来自用户真实对局；系统依据重复错误标签和当前画像安排' "
        "WHERE source_ply BETWEEN 1 AND 999999 "
        "AND source_game_id IN (SELECT id FROM games WHERE user_id=?)");
    updatePositions.addBindValue(userId);
    if (!updatePositions.exec()) return fail(updatePositions);

    int completedGames = 0;
    int analyzedMoves = 0;
    QSqlQuery totals(database_);
    totals.prepare(
        "SELECT (SELECT COUNT(*) FROM games WHERE user_id=? "
        "AND result NOT IN ('ongoing','abandoned')), "
        "(SELECT COUNT(*) FROM analyses a JOIN moves m ON m.game_id=a.game_id AND m.ply=a.ply "
        "JOIN games g ON g.id=a.game_id WHERE g.user_id=? AND m.side='red')");
    totals.addBindValue(userId);
    totals.addBindValue(userId);
    if (!totals.exec() || !totals.next()) return fail(totals);
    completedGames = totals.value(0).toInt();
    analyzedMoves = totals.value(1).toInt();

    QMap<QString, QStringList> definitions;
    definitions["candidate_moves"] = {QString::fromUtf8(u8"候选着选择"),
        QString::fromUtf8(u8"比较候选着的流程可能不稳定"),
        QString::fromUtf8(u8"每题先写出至少两个候选着，再比较对方最强回应")};
    definitions["time_management"] = {QString::fromUtf8(u8"时间管理"),
        QString::fromUtf8(u8"复杂局面中可能过快落子"),
        QString::fromUtf8(u8"明显变化出现时强制执行三秒检查表")};
    definitions["missed_mate"] = {QString::fromUtf8(u8"将杀识别"),
        QString::fromUtf8(u8"强制将杀的搜索可能不完整"),
        QString::fromUtf8(u8"练习寻找连续将军和最短杀法")};
    definitions["missed_threat"] = {QString::fromUtf8(u8"威胁识别"),
        QString::fromUtf8(u8"对方直接威胁检查可能不稳定"),
        QString::fromUtf8(u8"落子前依次检查对方将军、吃子和直接威胁")};
    definitions["calculation_depth"] = {QString::fromUtf8(u8"战术计算"),
        QString::fromUtf8(u8"连续计算深度可能不足"),
        QString::fromUtf8(u8"计算三步强制变化，并写出对方最强回应")};
    definitions["poor_development"] = {QString::fromUtf8(u8"开局出子"),
        QString::fromUtf8(u8"开局出子效率有待验证"),
        QString::fromUtf8(u8"复查二十步内的重复走子和未出动子力")};
    definitions["endgame_technique"] = {QString::fromUtf8(u8"残局能力"),
        QString::fromUtf8(u8"残局决策稳定性有待提高"),
        QString::fromUtf8(u8"按主题重复训练本人的残局失误局面")};

    QSqlQuery clearSnapshot(database_);
    clearSnapshot.prepare("DELETE FROM profile_snapshots WHERE user_id=? AND through_games=?");
    clearSnapshot.addBindValue(userId);
    clearSnapshot.addBindValue(completedGames);
    if (!clearSnapshot.exec()) return fail(clearSnapshot);

    for (auto it = definitions.cbegin(); it != definitions.cend(); ++it) {
        QSqlQuery evidence(database_);
        evidence.prepare(
            "SELECT COUNT(*), COUNT(DISTINCT game_id), "
            "COALESCE(SUM(CASE WHEN game_id IN (SELECT id FROM games WHERE user_id=? "
            "ORDER BY id DESC LIMIT 5) THEN 1 ELSE 0 END),0), "
            "COALESCE(SUM(CASE WHEN game_id IN (SELECT id FROM games WHERE user_id=? "
            "ORDER BY id DESC LIMIT 5 OFFSET 5) THEN 1 ELSE 0 END),0) "
            "FROM diagnosis_tags WHERE user_id=? AND tag=?");
        evidence.addBindValue(userId);
        evidence.addBindValue(userId);
        evidence.addBindValue(userId);
        evidence.addBindValue(it.key());
        if (!evidence.exec() || !evidence.next()) return fail(evidence);
        const int evidenceCount = evidence.value(0).toInt();
        const int gameCount = evidence.value(1).toInt();
        const int recent = evidence.value(2).toInt();
        const int previous = evidence.value(3).toInt();
        const double rate = static_cast<double>(evidenceCount) / std::max(10, analyzedMoves);
        const int score = std::clamp(qRound(100.0 - std::min(75.0, rate * 400.0)), 10, 100);
        const double confidence = evidenceCount == 0 ? 0.0
            : std::min(0.95, 0.20 + gameCount * 0.15 + evidenceCount * 0.08);
        QString status = "insufficient_data";
        if (evidenceCount == 1) status = "isolated";
        else if (gameCount >= 2) status = recent >= 3 ? "stable_weakness" : "needs_verification";
        QString trend = "stable";
        if (previous > 0 && recent + 1 < previous) trend = "improving";
        else if (recent > previous + 1) trend = "worsening";

        // 专项训练成绩回流：同标签题目的独立正确率。
        QSqlQuery trainingStats(database_);
        trainingStats.prepare(
            "SELECT COUNT(*), COALESCE(SUM(CASE WHEN a.correct=1 AND a.hint_count=0 "
            "THEN 1 ELSE 0 END),0) FROM training_attempts a "
            "JOIN training_positions p ON p.id=a.training_position_id "
            "WHERE p.diagnosis_tag=? AND p.source_game_id IN "
            "(SELECT id FROM games WHERE user_id=?)");
        trainingStats.addBindValue(it.key());
        trainingStats.addBindValue(userId);
        if (!trainingStats.exec() || !trainingStats.next()) return fail(trainingStats);
        const int trainingAttempts = trainingStats.value(0).toInt();
        const int trainingCorrect = trainingStats.value(1).toInt();
        const double trainingAccuracy = trainingAttempts > 0
            ? static_cast<double>(trainingCorrect) / trainingAttempts : -1.0;
        if (trainingAttempts >= 3 && trainingAccuracy >= 0.70) {
            status = "training_verified";
        }

        QSqlQuery snapshot(database_);
        snapshot.prepare(
            "INSERT INTO profile_snapshots(user_id,through_games,dimension,title,score,"
            "confidence,status,trend,evidence_count,game_count,hypothesis,"
            "recommended_training,training_attempts,training_accuracy,created_at) "
            "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
        snapshot.addBindValue(userId);
        snapshot.addBindValue(completedGames);
        snapshot.addBindValue(it.key());
        snapshot.addBindValue(it.value()[0]);
        snapshot.addBindValue(score);
        snapshot.addBindValue(confidence);
        snapshot.addBindValue(status);
        snapshot.addBindValue(trend);
        snapshot.addBindValue(evidenceCount);
        snapshot.addBindValue(gameCount);
        snapshot.addBindValue(it.value()[1]);
        snapshot.addBindValue(it.value()[2]);
        snapshot.addBindValue(trainingAttempts);
        snapshot.addBindValue(trainingAccuracy);
        snapshot.addBindValue(now);
        if (!snapshot.exec()) return fail(snapshot);
    }

    QSqlQuery planCheck(database_);
    planCheck.prepare("SELECT id FROM training_plans WHERE user_id=? AND through_games=?");
    planCheck.addBindValue(userId);
    planCheck.addBindValue(completedGames);
    if (!planCheck.exec()) return fail(planCheck);
    const bool planAtCurrentMilestone = planCheck.next();
    QSqlQuery anyPlan(database_);
    anyPlan.prepare("SELECT 1 FROM training_plans WHERE user_id=? LIMIT 1");
    anyPlan.addBindValue(userId);
    if (!anyPlan.exec()) return fail(anyPlan);
    const bool hasAnyPlan = anyPlan.next();
    if (!planAtCurrentMilestone && (!hasAnyPlan || (completedGames > 0 && completedGames % 10 == 0))) {
        QSqlQuery priority(database_);
        priority.prepare(
            "SELECT dimension,hypothesis,confidence,status,evidence_count,game_count,title,"
            "recommended_training FROM profile_snapshots WHERE user_id=? AND through_games=? "
            "AND evidence_count>0 ORDER BY score ASC, confidence DESC LIMIT 1");
        priority.addBindValue(userId);
        priority.addBindValue(completedGames);
        if (!priority.exec()) return fail(priority);
        if (priority.next()) {
        const QString focus = priority.value(0).toString();
        const QString hypothesis = priority.value(1).toString();
        const double confidence = priority.value(2).toDouble();
        const QString status = priority.value(3).toString();
        const int evidenceCount = priority.value(4).toInt();
        const int gameCount = priority.value(5).toInt();
        const QString title = priority.value(6).toString();
        const QString exercise = priority.value(7).toString();
        QSqlQuery plan(database_);
        plan.prepare(
            "INSERT INTO training_plans(user_id,through_games,focus_dimension,hypothesis,"
            "confidence,status,success_metric,review_after_games,created_at) "
            "VALUES(?,?,?,?,?,?,?,?,?)");
        plan.addBindValue(userId);
        plan.addBindValue(completedGames);
        plan.addBindValue(focus);
        plan.addBindValue(hypothesis);
        plan.addBindValue(confidence);
        plan.addBindValue(status);
        plan.addBindValue(QString::fromUtf8(
            u8"未来五盘同类错误比当前阶段减少 30%，专项训练正确率达到 70%"));
        plan.addBindValue(5);
        plan.addBindValue(now);
        if (!plan.exec()) return fail(plan);
        const qint64 planId = plan.lastInsertId().toLongLong();
        const QString reason = QString::fromUtf8(
            u8"画像证据 %1 条，来自 %2 盘；当前置信度 %3")
            .arg(evidenceCount).arg(gameCount).arg(confidence, 0, 'f', 2);
        const QVector<QStringList> items = {
            {focus, QString::fromUtf8(u8"个人历史错局：") + title, "6", reason},
            {"__checklist__", exercise, "3", QString::fromUtf8(u8"独立答对且不使用提示，建立可重复的落子前检查流程")},
            {"__transfer__", QString::fromUtf8(u8"后续五盘实战迁移检查"), "5",
             QString::fromUtf8(u8"验证训练是否迁移到后续真实对局")}
        };
        for (const QStringList &item : items) {
            QSqlQuery itemInsert(database_);
            itemInsert.prepare(
                "INSERT INTO training_plan_items(plan_id,diagnosis_tag,title,target_count,reason) "
                "VALUES(?,?,?,?,?)");
            itemInsert.addBindValue(planId);
            itemInsert.addBindValue(item[0]);
            itemInsert.addBindValue(item[1]);
            itemInsert.addBindValue(item[2].toInt());
            itemInsert.addBindValue(item[3]);
            if (!itemInsert.exec()) return fail(itemInsert);
        }

        // 整盘复盘的结构化训练任务合并进当前计划（可执行、可计数）。
        QSqlQuery reviewItems(database_);
        reviewItems.prepare(
            "SELECT rpi.game_id,rpi.seq,rpi.task,rpi.target_count,rpi.success_criteria "
            "FROM review_plan_items rpi JOIN games g ON g.id=rpi.game_id "
            "WHERE g.user_id=? "
            "AND NOT EXISTS (SELECT 1 FROM training_plan_items tpi "
            "WHERE tpi.plan_id=? AND tpi.review_game_id=rpi.game_id "
            "AND tpi.diagnosis_tag='__review__') "
            "ORDER BY rpi.id LIMIT 6");
        reviewItems.addBindValue(userId);
        reviewItems.addBindValue(planId);
        if (!reviewItems.exec()) return fail(reviewItems);
        while (reviewItems.next()) {
            QSqlQuery reviewInsert(database_);
            reviewInsert.prepare(
                "INSERT INTO training_plan_items(plan_id,diagnosis_tag,title,target_count,"
                "reason,review_game_id) VALUES(?,?,?,?,?,?)");
            reviewInsert.addBindValue(planId);
            reviewInsert.addBindValue(QStringLiteral("__review__"));
            reviewInsert.addBindValue(
                QString::fromUtf8(u8"复盘任务：%1").arg(reviewItems.value(2).toString()));
            reviewInsert.addBindValue(reviewItems.value(3).toInt());
            reviewInsert.addBindValue(reviewItems.value(4).toString());
            reviewInsert.addBindValue(reviewItems.value(0).toLongLong());
            if (!reviewInsert.exec()) return fail(reviewInsert);
        }
        }
    }

    // 计划生命周期验收：所有到期未验收计划，逐一比较焦点维度证据与训练正确率。
    {
        QSqlQuery pendingPlan(database_);
        pendingPlan.prepare(
            "SELECT id,through_games,focus_dimension,review_after_games "
            "FROM training_plans WHERE user_id=? AND evaluation='' "
            "AND through_games + review_after_games <= ? "
            "ORDER BY through_games ASC,id ASC");
        pendingPlan.addBindValue(userId);
        pendingPlan.addBindValue(completedGames);
        if (!pendingPlan.exec()) return fail(pendingPlan);
        while (pendingPlan.next()) {
            const qint64 planId = pendingPlan.value(0).toLongLong();
            const int throughGames = pendingPlan.value(1).toInt();
            const QString focus = pendingPlan.value(2).toString();

            QSqlQuery baseline(database_);
            baseline.prepare(
                "SELECT evidence_count FROM profile_snapshots "
                "WHERE user_id=? AND through_games=? AND dimension=?");
            baseline.addBindValue(userId);
            baseline.addBindValue(throughGames);
            baseline.addBindValue(focus);
            const int baselineEvidence =
                baseline.exec() && baseline.next() ? baseline.value(0).toInt() : 0;

            QSqlQuery current(database_);
            current.prepare(
                "SELECT COUNT(*), COALESCE(SUM(CASE WHEN game_id IN "
                "(SELECT id FROM games WHERE user_id=? ORDER BY id DESC LIMIT 5) "
                "THEN 1 ELSE 0 END),0) FROM diagnosis_tags WHERE user_id=? AND tag=?");
            current.addBindValue(userId);
            current.addBindValue(userId);
            current.addBindValue(focus);
            if (!current.exec() || !current.next()) return fail(current);
            const int currentRecent = current.value(1).toInt();

            int trainingAttempts = 0;
            double trainingAccuracy = -1.0;
            QSqlQuery training(database_);
            training.prepare(
                "SELECT training_attempts,training_accuracy FROM profile_snapshots "
                "WHERE user_id=? AND through_games=? AND dimension=?");
            training.addBindValue(userId);
            training.addBindValue(completedGames);
            training.addBindValue(focus);
            if (!training.exec()) return fail(training);
            if (training.next()) {
                trainingAttempts = training.value(0).toInt();
                trainingAccuracy = training.value(1).toDouble();
            }

            const bool trainingPassed =
                trainingAttempts >= 3 && trainingAccuracy >= 0.70;
            const bool evidenceReduced =
                baselineEvidence > 0 && currentRecent * 7 <= baselineEvidence * 10;
            const QString verdict = trainingPassed || evidenceReduced
                ? QStringLiteral("succeeded:") : QStringLiteral("failed:");
            QString summary;
            if (trainingAttempts > 0) {
                summary = QString::fromUtf8(
                    u8"专项训练 %1 次正确率 %2%，近期同类证据 %3 条（基线 %4）")
                    .arg(trainingAttempts)
                    .arg(qRound(trainingAccuracy * 100))
                    .arg(currentRecent).arg(baselineEvidence);
            } else {
                summary = QString::fromUtf8(u8"近期同类证据 %1 条（基线 %2），尚未进行专项训练")
                    .arg(currentRecent).arg(baselineEvidence);
            }
            QSqlQuery evaluate(database_);
            evaluate.prepare("UPDATE training_plans SET evaluation=? WHERE id=?");
            evaluate.addBindValue(verdict + summary);
            evaluate.addBindValue(planId);
            if (!evaluate.exec()) return fail(evaluate);
        }
    }

    if (!database_.commit()) {
        database_.rollback();
        if (errorMessage) *errorMessage = database_.lastError().text();
        return false;
    }
    return true;
}

QVector<GameDatabase::ProfileDimension> GameDatabase::profileDimensions(qint64 userId) const
{
    QVector<ProfileDimension> dimensions;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT dimension,title,score,confidence,status,trend,evidence_count,game_count,"
        "hypothesis,recommended_training,training_attempts,training_accuracy "
        "FROM profile_snapshots WHERE user_id=? "
        "AND through_games=(SELECT MAX(through_games) FROM profile_snapshots WHERE user_id=?) "
        "ORDER BY CASE WHEN evidence_count=0 THEN 1 ELSE 0 END, score ASC");
    query.addBindValue(userId);
    query.addBindValue(userId);
    if (!query.exec()) return dimensions;
    while (query.next()) {
        ProfileDimension dimension;
        dimension.dimension = query.value(0).toString();
        dimension.title = query.value(1).toString();
        dimension.score = query.value(2).toInt();
        dimension.confidence = query.value(3).toDouble();
        dimension.status = query.value(4).toString();
        dimension.trend = query.value(5).toString();
        dimension.evidenceCount = query.value(6).toInt();
        dimension.gameCount = query.value(7).toInt();
        dimension.hypothesis = query.value(8).toString();
        dimension.recommendedTraining = query.value(9).toString();
        dimension.trainingAttempts = query.value(10).toInt();
        dimension.trainingAccuracy = query.value(11).toDouble();
        dimensions.push_back(dimension);
    }
    return dimensions;
}

GameDatabase::TrainingPlan GameDatabase::currentTrainingPlan(qint64 userId) const
{
    TrainingPlan result;
    QSqlQuery plan(database_);
    plan.prepare(
        "SELECT id,user_id,through_games,focus_dimension,hypothesis,confidence,status,"
        "success_metric,review_after_games,evaluation,created_at FROM training_plans "
        "WHERE user_id=? ORDER BY through_games DESC,id DESC LIMIT 1");
    plan.addBindValue(userId);
    if (!plan.exec() || !plan.next()) return result;
    result.id = plan.value(0).toLongLong();
    result.userId = plan.value(1).toLongLong();
    result.throughGames = plan.value(2).toInt();
    result.focusDimension = plan.value(3).toString();
    result.hypothesis = plan.value(4).toString();
    result.confidence = plan.value(5).toDouble();
    result.status = plan.value(6).toString();
    result.successMetric = plan.value(7).toString();
    result.reviewAfterGames = plan.value(8).toInt();
    result.evaluation = plan.value(9).toString();
    result.createdAt = plan.value(10).toString();

    QSqlQuery items(database_);
    items.prepare(
        "SELECT i.id,i.diagnosis_tag,i.title,i.target_count,"
        "CASE WHEN i.diagnosis_tag='__transfer__' THEN "
        "(SELECT COUNT(*) FROM games g WHERE g.user_id=? AND g.finished_at>=? "
        "AND g.result NOT IN ('ongoing','abandoned')) "
        "WHEN i.diagnosis_tag='__checklist__' THEN "
        "(SELECT COUNT(*) FROM training_attempts a JOIN training_positions p "
        "ON p.id=a.training_position_id WHERE p.source_game_id IN "
        "(SELECT id FROM games WHERE user_id=?) AND a.attempted_at>=? "
        "AND a.correct=1 AND a.hint_count=0) "
        "WHEN i.diagnosis_tag='__review__' THEN "
        "(SELECT COUNT(*) FROM training_attempts a JOIN training_positions p "
        "ON p.id=a.training_position_id WHERE p.source_game_id=i.review_game_id "
        "AND a.correct=1 AND a.hint_count=0) ELSE "
        "(SELECT COUNT(*) FROM training_attempts a JOIN training_positions p "
        "ON p.id=a.training_position_id WHERE p.diagnosis_tag=i.diagnosis_tag "
        "AND p.source_game_id IN (SELECT id FROM games WHERE user_id=?) "
        "AND a.attempted_at>=?) END,i.reason FROM training_plan_items i "
        "WHERE i.plan_id=? ORDER BY i.id");
    items.addBindValue(userId);
    items.addBindValue(result.createdAt);
    items.addBindValue(userId);
    items.addBindValue(result.createdAt);
    items.addBindValue(userId);
    items.addBindValue(result.createdAt);
    items.addBindValue(result.id);
    if (items.exec()) {
        while (items.next()) {
            result.items.push_back(TrainingPlanItem{
                items.value(0).toLongLong(), items.value(1).toString(),
                items.value(2).toString(), items.value(3).toInt(),
                items.value(4).toInt(), items.value(5).toString()});
        }
    }
    return result;
}

QString GameDatabase::databasePath() const
{
    return database_path_;
}

qint64 GameDatabase::saveFavoriteScore(const FavoriteScore &score,
                                       QString *errorMessage)
{
    QSqlQuery query(database_);
    query.prepare(
        "INSERT INTO favorite_scores(user_id,title,source_file,source_format,"
        "initial_board,side_to_move,moves,raw_content,created_at) "
        "VALUES(?,?,?,?,?,?,?,?,?)");
    query.addBindValue(score.userId);
    query.addBindValue(score.title);
    query.addBindValue(score.sourceFile);
    query.addBindValue(score.sourceFormat);
    query.addBindValue(score.initialBoard);
    query.addBindValue(score.sideToMove);
    query.addBindValue(score.moves);
    query.addBindValue(score.rawContent);
    query.addBindValue(score.createdAt.isEmpty()
                           ? QDateTime::currentDateTime().toString(Qt::ISODateWithMs)
                           : score.createdAt);
    if (!query.exec()) {
        if (errorMessage) *errorMessage = query.lastError().text();
        return -1;
    }
    return query.lastInsertId().toLongLong();
}

QVector<GameDatabase::FavoriteScore> GameDatabase::favoriteScores(qint64 userId) const
{
    QVector<FavoriteScore> result;
    QSqlQuery query(database_);
    query.prepare(
        "SELECT id,user_id,title,source_file,source_format,initial_board,side_to_move,"
        "moves,raw_content,created_at FROM favorite_scores WHERE user_id=? ORDER BY id DESC");
    query.addBindValue(userId);
    if (!query.exec()) return result;
    while (query.next()) {
        FavoriteScore score;
        score.id = query.value(0).toLongLong();
        score.userId = query.value(1).toLongLong();
        score.title = query.value(2).toString();
        score.sourceFile = query.value(3).toString();
        score.sourceFormat = query.value(4).toString();
        score.initialBoard = query.value(5).toString();
        score.sideToMove = query.value(6).toString();
        score.moves = query.value(7).toString();
        score.rawContent = query.value(8).toString();
        score.createdAt = query.value(9).toString();
        result.push_back(score);
    }
    return result;
}

QString GameDatabase::sideName(XiangqiGame::Side side)
{
    return side == XiangqiGame::Side::Red ? "red" : "black";
}

QString GameDatabase::resultName(XiangqiGame::GameResult result)
{
    switch (result) {
    case XiangqiGame::GameResult::RedWins: return "red_wins";
    case XiangqiGame::GameResult::BlackWins: return "black_wins";
    case XiangqiGame::GameResult::Draw: return "draw";
    case XiangqiGame::GameResult::Ongoing: return "ongoing";
    }
    return "ongoing";
}

QString GameDatabase::pieceCode(const std::optional<XiangqiGame::Piece> &piece)
{
    if (!piece.has_value()) {
        return QString();
    }
    QChar code;
    switch (piece->type) {
    case XiangqiGame::PieceType::General: code = 'K'; break;
    case XiangqiGame::PieceType::Advisor: code = 'A'; break;
    case XiangqiGame::PieceType::Elephant: code = 'E'; break;
    case XiangqiGame::PieceType::Horse: code = 'H'; break;
    case XiangqiGame::PieceType::Rook: code = 'R'; break;
    case XiangqiGame::PieceType::Cannon: code = 'C'; break;
    case XiangqiGame::PieceType::Soldier: code = 'S'; break;
    }
    return piece->side == XiangqiGame::Side::Red ? QString(code)
                                                  : QString(code.toLower());
}

QString GameDatabase::pieceCode(const XiangqiGame::Piece &piece)
{
    return pieceCode(std::optional<XiangqiGame::Piece>(piece));
}

bool GameDatabase::isCanonicalWeaknessTag(const QString &tag)
{
    static const QStringList canonical = {
        QStringLiteral("missed_mate"),
        QStringLiteral("time_management"),
        QStringLiteral("poor_development"),
        QStringLiteral("endgame_technique"),
        QStringLiteral("missed_threat"),
        QStringLiteral("calculation_depth"),
        QStringLiteral("candidate_moves"),
    };
    return canonical.contains(tag);
}
