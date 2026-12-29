#include "cover_cache.hpp"

#include <QBuffer>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QTimer>

namespace nl {
// The synthetic index deliberately ignores paths. They must never reach the network.
QString cover_key(const QString&, const QString& sha) {
    return sha.startsWith('0') ? QString() : QStringLiteral("Example #1 + 2 (World)");
}
} // namespace nl

namespace {
class MockReply final : public QNetworkReply {
public:
    MockReply(const QByteArray& bytes, int status, QObject* parent) : QNetworkReply(parent) {
        data_.setData(bytes);
        data_.open(QIODevice::ReadOnly);
        open(QIODevice::ReadOnly);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
        QTimer::singleShot(5, this, [this] {
            emit readyRead();
            if (!isFinished()) complete();
        });
    }
    void abort() override {
        setError(OperationCanceledError, QStringLiteral("cancelled"));
        complete();
    }
protected:
    qint64 readData(char* out, qint64 max) override { return data_.read(out, max); }
private:
    void complete() { setFinished(true); emit finished(); }
    QBuffer data_;
};

class Network final : public QNetworkAccessManager {
public:
    QByteArray data;
    int status{200}, count{}, active{}, peak{};
    bool valid{true};
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& req, QIODevice* body) override {
        ++count;
        peak = qMax(peak, ++active);
        valid &= op == GetOperation && !body && req.transferTimeout() > 0 &&
                 req.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt() == QNetworkRequest::ManualRedirectPolicy &&
                 req.url().host() == QLatin1String("raw.githubusercontent.com") && req.url().scheme() == QLatin1String("https") &&
                 req.url().path().endsWith(QLatin1String("/Named_Boxarts/Example #1 + 2 (World).png")) &&
                 !req.url().hasQuery() && !req.url().hasFragment();
        auto* reply = new MockReply(data, status, this);
        connect(reply, &QNetworkReply::finished, this, [this] { --active; });
        return reply;
    }
};
} // namespace

#define CHECK(condition) do { if (!(condition)) { qCritical("Check failed at line %d: %s", __LINE__, #condition); return 1; } } while (0)

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    Network network;
    QImage art(64, 32, QImage::Format_RGB32);
    art.fill(Qt::green);
    QBuffer png(&network.data);
    CHECK(png.open(QIODevice::WriteOnly) && art.save(&png, "PNG"));
    png.close();
    const auto original = network.data;
    const QString privatePath = QStringLiteral("private/renamed.bin");
    const auto hash = [](char c) { return QString(64, QLatin1Char(c)); };
    QSet<QString> loaded;
    const auto capture = [&](const QString& id, const QString& sha, const QString& file) {
        if (QFileInfo(file).baseName() == sha && QImage(file).pixelColor(0, 0) == Qt::green) loaded.insert(id);
    };
    const auto drain = [](nl::CoverCache& cache) {
        QElapsedTimer clock;
        clock.start();
        while (cache.busy() && clock.elapsed() < 5000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        return !cache.busy();
    };
    {
        nl::CoverCache cache(dir.path(), network);
        QObject::connect(&cache, &nl::CoverCache::ready, capture);
        cache.request("bad", privatePath, "../bad");
        cache.request("unknown", privatePath, hash('0'));
        cache.request("a", privatePath, hash('1'));
        cache.request("duplicate", privatePath, hash('1'));
        cache.request("b", privatePath, hash('2'));
        cache.request("c", privatePath, hash('3'));
        CHECK(drain(cache) && network.valid && network.count == 3 && network.peak <= 2);
        CHECK(loaded.size() == 4 && loaded.contains("duplicate"));
        network.status = 302;
        cache.request("redirect", privatePath, hash('4'));
        CHECK(drain(cache));
        network.status = 200;
        network.data = "invalid";
        cache.request("bad-format", privatePath, hash('5'));
        CHECK(drain(cache));
        network.data = original + QByteArray(2 * 1024 * 1024, 'x');
        cache.request("too-large", privatePath, hash('6'));
        CHECK(drain(cache) && loaded.size() == 4 && network.count == 6);
    }
    nl::CoverCache offline(dir.path(), network);
    QObject::connect(&offline, &nl::CoverCache::ready, capture);
    offline.setEnabled(false);
    offline.request("offline", privatePath, hash('1'));
    offline.request("missing", privatePath, hash('7'));
    CHECK(drain(offline) && loaded.contains("offline") && !loaded.contains("missing") && network.count == 6);
    return 0;
}
