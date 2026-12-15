// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DSPUT_TEST_UTILS_H
#define DSPUT_TEST_UTILS_H

// dde-shell-plugin 单元测试公共设施。
//
// 测试策略:所有 DBus 交互都落在自建的私有 session 总线上,彻底隔离
// 真实的 org.deepin.mail / org.desktopspec.ApplicationManager1 服务:
//   1. 启动 dbus-daemon --session --nofork 并捕获总线地址(跨进程通过
//      /tmp 地址文件复用残留守护进程,避免在信号被安全策略拦截的机器上
//      无限累积);
//   2. 把进程内 Qt "session" 连接指向私有总线 —— Qt ≥6.x 的
//      sessionBus() 连接一旦建立便无法重定向(disconnectFromBus 后
//      sessionBus() 仍返回旧连接),因此本头文件在静态初始化阶段
//      (先于 main 与 DApplication 构造)就完成地址预置,使进程内
//      第一次 sessionBus() 调用(无论来自 DTK 初始化还是测试夹具)
//      都直接落到私有总线上;
//   3. 在私有总线上注册 QDBusAbstractAdaptor 模拟 mail 服务与 AM1 服务,
//      支持正常应答 / 错误应答 / 载荷注入。
//
// 注意:部分 UOS 环境的安全策略会拦截发往 dbus-daemon 的信号,导致
// 测试进程无法终止自己拉起的守护进程。因此:
//   - 守护进程经 POSIX fork/exec 拉起,句柄故意不跟踪销毁:Qt ≥6.5 的
//     ~QProcess 会对仍存活的子进程同步等待至多 30s,而测试主流程以
//     _exit() 结束,可完全绕开这段阻塞;
//   - 守护进程地址写入 /tmp/dm-ut-session-bus-<uid>.addr,后续测试
//     进程优先复用存活实例(经真实 unix connect 探活),仅在其不存在
//     时才拉起新进程。
//
// 使用限制:本目录测试须以 --gtest_filter=<本目录套件名> 运行(例如
// ./deepin-mail-test --gtest_filter='MailProberTest.*'),test-prj-running.sh
// 即如此;无过滤地运行整个二进制时,静态引导不会接管总线,本目录
// 测试会因无法获得私有总线而失败(其余套件不受影响)。

#include <gtest/gtest.h>

#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusContext>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QSharedPointer>
#include <QThread>
#include <QTimer>
#include <QVariantMap>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "mailprober.h"

// MailSnapshot 的元类型声明位于 mailprober.h

// ============================ 私有会话总线 ============================
namespace DspPrivateBus {

struct BusState {
    bool verified = false;   // "session" 连接已确认落在私有总线上
    int users = 0;           // 当前持有私有总线的夹具数
    qint64 ownedPid = 0;     // 本进程拉起的守护进程 PID(0 = 复用自地址文件)
    QString address;         // 当前会话总线地址
};

inline BusState &state()
{
    // 故意泄漏:进程退出以 _exit() 结束,无需析构
    static BusState *s = new BusState;
    return *s;
}

inline QString addressFilePath()
{
    return QStringLiteral("/tmp/dm-ut-session-bus-%1.addr").arg(::getuid());
}

inline bool readAddressFile(QString *addr, qint64 *pid)
{
    QFile f(addressFilePath());
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QList<QByteArray> lines = f.readAll().split('\n');
    if (lines.size() < 2)
        return false;
    *addr = QString::fromUtf8(lines.at(0).trimmed());
    *pid = QString::fromUtf8(lines.at(1).trimmed()).toLongLong();
    return !addr->isEmpty() && *pid > 0;
}

inline void writeAddressFile(const QString &addr, qint64 pid)
{
    QFile f(addressFilePath());
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(addr.toUtf8() + '\n');
        f.write(QByteArray::number(pid) + '\n');
    }
}

// 经真实 unix connect 探活:死进程残留的 socket 文件会连接失败
inline bool probeAlive(const QString &addr)
{
    // 地址形如 unix:path=/tmp/xxx,guid=...;取 path= 的值
    QString path;
    for (const QString &part : addr.split(',')) {
        const int eq = part.indexOf('=');
        if (eq > 0 && part.left(eq) == QStringLiteral("unix:path")) {
            path = part.mid(eq + 1);
            break;
        }
    }
    if (path.isEmpty())
        return false;
    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return false;
    sockaddr_un sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    const QByteArray p = path.toLocal8Bit();
    if (p.size() >= static_cast<int>(sizeof(sa.sun_path))) {
        ::close(fd);
        return false;
    }
    std::memcpy(sa.sun_path, p.constData(), p.size() + 1);
    const int rc = ::connect(fd, reinterpret_cast<sockaddr *>(&sa), sizeof(sa));
    const bool ok = rc == 0 || errno == EINPROGRESS;
    ::close(fd);
    return ok;
}

// POSIX fork/exec 拉起 dbus-daemon 并从管道读取地址与 PID。
// 不用 QProcess:静态初始化阶段尚无 QCoreApplication,且刻意不跟踪
// 子进程句柄以绕开 Qt ≥6.5 对存活子进程的 30s 析构等待。
// 使用专用最小配置(不包含系统 session.conf):不加载任何系统服务
// 目录,StartServiceByName 对未注册名称只会返回 ServiceUnknown,
// 绝不会 autolaunch 真实的 /usr/bin/deepin-mail 应用。
// 同时声明 EXTERNAL 与 ANONYMOUS 并允许匿名:dpkg 打包在 fakeroot
// 下运行时,LD_PRELOAD 伪装 getuid() 使 EXTERNAL 认证声称的 uid 与
// 内核 SO_PEERCRED 的真实 uid 不符而必然被拒;客户端(libdbus)在
// EXTERNAL 失败后按 daemon 机制列表自动降级 ANONYMOUS,普通环境
// 下仍优先 EXTERNAL,行为不变。
inline bool spawnDaemon(QString *addr, qint64 *pid)
{
    int fds[2];
    if (::pipe(fds) != 0)
        return false;
    const pid_t child = ::fork();
    if (child < 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        return false;
    }
    if (child == 0) {
        // 子进程: 用纯 POSIX 生成专用总线配置(listen 路径含自身 PID,
        // 避免与信号拦截机器上残留的旧守护进程冲突)
        char confPath[128] = {0};
        char listenPath[128] = {0};
        const int uid = static_cast<int>(::getuid());
        const int self = static_cast<int>(::getpid());
        ::snprintf(confPath, sizeof(confPath), "/tmp/dm-ut-bus-%d-%d.conf", uid, self);
        ::snprintf(listenPath, sizeof(listenPath), "/tmp/dm-ut-bus-%d-%d", uid, self);
        char xml[1024];
        const int n = ::snprintf(xml, sizeof(xml),
            "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\"\n"
            " \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
            "<busconfig>\n"
            "  <type>session</type>\n"
            "  <listen>unix:path=%s</listen>\n"
            "  <auth>EXTERNAL</auth>\n"
            "  <auth>ANONYMOUS</auth>\n"
            "  <allow_anonymous/>\n"
            "  <policy context=\"default\">\n"
            "    <allow send_destination=\"*\" eavesdrop=\"true\"/>\n"
            "    <allow eavesdrop=\"true\"/>\n"
            "    <allow own=\"*\"/>\n"
            "  </policy>\n"
            "</busconfig>\n",
            listenPath);
        const int cfd = ::open(confPath, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (cfd >= 0) {
            ::ssize_t off = 0;
            while (off < n) {
                const ::ssize_t w = ::write(cfd, xml + off, n - off);
                if (w <= 0)
                    break;
                off += w;
            }
            ::close(cfd);
        }
        ::close(fds[0]);
        ::dup2(fds[1], STDOUT_FILENO);
        ::dup2(fds[1], STDERR_FILENO);
        ::close(fds[1]);
        ::execlp("dbus-daemon", "dbus-daemon", "--nofork",
                 "--nopidfile", "--config-file", confPath,
                 "--print-address=1", "--print-pid=1",
                 static_cast<char *>(nullptr));
        ::_exit(127);
    }
    ::close(fds[1]);
    FILE *fp = ::fdopen(fds[0], "r");
    char line1[512] = {0};
    char line2[64] = {0};
    const bool ok = std::fgets(line1, sizeof(line1), fp) != nullptr
                    && std::fgets(line2, sizeof(line2), fp) != nullptr;
    ::fclose(fp);
    if (!ok)
        return false;
    *addr = QString::fromUtf8(line1).trimmed();
    *pid = QString::fromUtf8(line2).trimmed().toLongLong();
    return !addr->isEmpty() && *pid > 0;
}

// 复用既有守护进程或拉起新的,并把会话总线环境指向它(幂等)
inline void attachEnvironment()
{
    BusState &st = state();
    if (!st.address.isEmpty() && st.verified)
        return;
    QString addr;
    qint64 pid = 0;
    bool owned = false;
    if (!(readAddressFile(&addr, &pid) && probeAlive(addr))) {
        if (!spawnDaemon(&addr, &pid))
            return;
        owned = true;
        writeAddressFile(addr, pid);
    }
    qputenv("DBUS_SESSION_BUS_ADDRESS", addr.toUtf8());
    st.address = addr;
    if (owned)
        st.ownedPid = pid;
}

// 判断连接是否落在私有总线上:全新私有总线上名字极少
// (真实用户会话总线通常有上百个名字);超时 2s,防止对死总线长时间阻塞
inline bool isPrivateBus(const QDBusConnection &c)
{
    if (!c.isConnected())
        return false;
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/"),
        QStringLiteral("org.freedesktop.DBus"), QStringLiteral("ListNames"));
    // 超时 2s, 防止对死总线长时间阻塞
    const QDBusMessage reply = c.call(msg, QDBus::Block, 2000);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
        return false;
    return reply.arguments().constFirst().toStringList().size() <= 5;
}

// 二进制启动阶段(先于 main 与 DApplication 构造)执行:仅当本次运行
// 的正是本目录测试套件时,把会话总线环境指向私有总线。此后进程内第一
// 次 sessionBus() 调用即连接私有总线,后续无法再重定向也无重定向必要。
// 收尾由 gtest 全局环境在全部用例结束后尝试终止守护进程并清理地址文件
// (信号被拦截的机器上终止失败,守护进程留给后续进程复用,无害)。
class DspBusEnvironment : public ::testing::Environment
{
public:
    void TearDown() override
    {
        BusState &st = state();
        if (st.ownedPid > 0) {
            ::kill(static_cast<pid_t>(st.ownedPid), SIGTERM);
            ::kill(static_cast<pid_t>(st.ownedPid), SIGKILL);
            st.ownedPid = 0;
        }
        QFile::remove(addressFilePath());
    }
};

inline void bootstrapIfNeeded()
{
    QFile f(QStringLiteral("/proc/self/cmdline"));
    if (!f.open(QIODevice::ReadOnly))
        return;
    static const char *kSuites[] = {
        "MailProberTest", "MailControllerTest", "MailPluginTest"
    };
    bool match = false;
    const QList<QByteArray> args = f.readAll().split('\0');
    for (const QByteArray &a : args) {
        if (!a.startsWith("--gtest_filter="))
            continue;
        const QByteArray val = a.mid(QByteArrayLiteral("--gtest_filter=").size());
        for (const char *suite : kSuites) {
            if (val.contains(suite)) {
                match = true;
                break;
            }
        }
        if (match)
            break;
    }
    if (!match)
        return;
    attachEnvironment();
    ::testing::AddGlobalTestEnvironment(new DspBusEnvironment);
}

}  // namespace DspPrivateBus

namespace {
struct DspBusBootstrap {
    DspBusBootstrap() { DspPrivateBus::bootstrapIfNeeded(); }
};
// 本头文件被多个翻译单元包含,每个实例重复执行 attachEnvironment() 幂等
DspBusBootstrap s_dspBusBootstrap;
}  // namespace

// 供测试夹具持有:验证并复用进程内共享的私有 session 总线连接。
// 实际的地址预置由静态初始化器完成;start() 只做确认(必要时兜底重连)。
class PrivateSessionBus
{
public:
    ~PrivateSessionBus() { stop(); }

    bool start()
    {
        if (m_holding)
            return true;
        DspPrivateBus::BusState &st = DspPrivateBus::state();
        if (!st.verified) {
            // 静态引导已预置地址:确认现有 "session" 连接已落在私有总线
            if (!st.address.isEmpty()) {
                st.verified = DspPrivateBus::isPrivateBus(
                    QDBusConnection::sessionBus());
            }
            if (!st.verified) {
                // 兜底:进程内尚无 "session" 连接时,接管环境并建立连接
                QString oldBase;
                {
                    QDBusConnection existing = QDBusConnection::sessionBus();
                    if (existing.isConnected())
                        oldBase = existing.baseService();
                }
                DspPrivateBus::attachEnvironment();
                if (DspPrivateBus::state().address.isEmpty())
                    return false;
                QDBusConnection::disconnectFromBus(QStringLiteral("session"));
                const quint64 deadline = QDateTime::currentMSecsSinceEpoch() + 5000;
                while (QDateTime::currentMSecsSinceEpoch() < deadline) {
                    QDBusConnection c = QDBusConnection::sessionBus();
                    if (c.isConnected() && c.baseService() != oldBase
                        && DspPrivateBus::isPrivateBus(c)) {
                        st.verified = true;
                        break;
                    }
                    QThread::msleep(20);
                }
                if (!st.verified)
                    return false;
            }
        }
        m_holding = true;
        ++st.users;
        return true;
    }

    void stop()
    {
        if (!m_holding)
            return;
        m_holding = false;
        DspPrivateBus::BusState &st = DspPrivateBus::state();
        --st.users;
        // 守护进程生命周期归进程所有:跨用例、跨夹具共享,由 gtest 全局
        // 环境 DspBusEnvironment 在全部用例结束后统一收尾
    }

private:
    bool m_holding = false;
};

class FakeMailData : public QObject, protected QDBusContext
{
    Q_OBJECT
public:
    explicit FakeMailData(QObject *parent = nullptr)
        : QObject(parent) { }

    QString accountsJson = QStringLiteral("{\"accounts\":[]}");
    QString unreadJson = QStringLiteral("{\"count\":0}");
    QString mailsJson = QStringLiteral("{\"mails\":[],\"count\":0}");
    QStringList failUnreadIds;   // 对这些账号的 GetUnread 调用回送错误
    QStringList failMailsIds;    // 对这些账号的 GetMails 调用回送错误
    bool failAccounts = false;
    int unreadCalls = 0;
    int mailsCalls = 0;

    void replyError(const QString &message)
    {
        sendErrorReply(QDBusError::Failed, message);
    }
};

// 完整 mail 服务: GetAccounts + GetUnread
class FakeMailAdaptor : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.deepin.mail")
public:
    explicit FakeMailAdaptor(FakeMailData *data)
        : QDBusAbstractAdaptor(data)
        , m_data(data) { }

public slots:
    QString GetAccounts()
    {
        if (m_data->failAccounts) {
            m_data->replyError(QStringLiteral("ut: GetAccounts forced failure"));
            return QString();
        }
        return m_data->accountsJson;
    }

    QString GetUnread(const QString &accountId)
    {
        ++m_data->unreadCalls;
        if (m_data->failUnreadIds.contains(accountId)) {
            m_data->replyError(QStringLiteral("ut: GetUnread forced failure"));
            return QString();
        }
        return m_data->unreadJson;
    }

    QString GetMails(const QString &accountId, const QString &folderName, int limit)
    {
        Q_UNUSED(folderName)
        Q_UNUSED(limit)
        ++m_data->mailsCalls;
        if (m_data->failMailsIds.contains(accountId)) {
            m_data->replyError(QStringLiteral("ut: GetMails forced failure"));
            return QString();
        }
        return m_data->mailsJson;
    }

private:
    FakeMailData *m_data;
};

// 残缺 mail 服务: 只实现 GetAccounts, GetUnread 调用将得到错误应答
class FakeMailAccountsOnlyAdaptor : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.deepin.mail")
public:
    explicit FakeMailAccountsOnlyAdaptor(FakeMailData *data)
        : QDBusAbstractAdaptor(data)
        , m_data(data) { }

public slots:
    QString GetAccounts() { return m_data->accountsJson; }

private:
    FakeMailData *m_data;
};

// 模拟 org.desktopspec.ApplicationManager1 的应用实例
class FakeAppManagerData : public QObject
{
    Q_OBJECT
public:
    explicit FakeAppManagerData(QObject *parent = nullptr)
        : QObject(parent) { }

    int launchCalls = 0;
    QString lastDesktopFile;
};

class FakeAppManagerAdaptor : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.desktopspec.ApplicationManager1.Application")
public:
    explicit FakeAppManagerAdaptor(FakeAppManagerData *data)
        : QDBusAbstractAdaptor(data)
        , m_data(data) { }

public slots:
    void Launch(const QString &desktopFile, const QStringList &actions, const QVariantMap &params)
    {
        Q_UNUSED(actions)
        Q_UNUSED(params)
        ++m_data->launchCalls;
        m_data->lastDesktopFile = desktopFile;
    }

private:
    FakeAppManagerData *m_data;
};

// 测试夹具: SetUp 建私有总线, TearDown 释放假服务并恢复总线
class DspTest : public ::testing::Test
{
public:
    enum MailServiceMode {
        MailServiceNone,         // 名称未注册 → NameHasOwner == false
        MailServiceNameOnly,     // 名称已注册但无对象 → GetAccounts 错误应答
        MailServiceFull,         // GetAccounts + GetUnread, 支持载荷与错误注入
        MailServiceAccountsOnly  // 仅 GetAccounts → GetUnread 错误应答
    };

protected:
    void SetUp() override
    {
        qRegisterMetaType<MailSnapshot>("MailSnapshot");
        // start() 内部完成守护进程拉起/复用与 "session" 连接重定向(进程内
        // 仅首次执行),后续用例直接复用同一条私有总线连接
        ASSERT_TRUE(m_bus.start());
        ASSERT_TRUE(QDBusConnection::sessionBus().isConnected());
    }

    void TearDown() override
    {
        releaseMailService();
        releaseAppManager();
        m_bus.stop();
    }

    QDBusConnection bus() const { return QDBusConnection::sessionBus(); }

    void installMailService(MailServiceMode mode)
    {
        releaseMailService();
        if (mode == MailServiceNone)
            return;
        ASSERT_TRUE(bus().registerService(QStringLiteral("org.deepin.mail")));
        if (mode == MailServiceNameOnly)
            return;
        m_mailData = std::make_unique<FakeMailData>();
        if (mode == MailServiceFull)
            new FakeMailAdaptor(m_mailData.get());
        else
            new FakeMailAccountsOnlyAdaptor(m_mailData.get());
        ASSERT_TRUE(bus().registerObject(QStringLiteral("/org/deepin/mail"), m_mailData.get()));
    }

    void releaseMailService()
    {
        if (m_mailData) {
            bus().unregisterObject(QStringLiteral("/org/deepin/mail"));
            m_mailData.reset();   // 适配器是其子对象, 一并析构
        }
        bus().unregisterService(QStringLiteral("org.deepin.mail"));
    }

    void installAppManager()
    {
        releaseAppManager();
        ASSERT_TRUE(bus().registerService(QStringLiteral("org.desktopspec.ApplicationManager1")));
        m_amData = std::make_unique<FakeAppManagerData>();
        new FakeAppManagerAdaptor(m_amData.get());
        ASSERT_TRUE(bus().registerObject(
            QStringLiteral("/org/desktopspec/ApplicationManager1/deepin_2dmail"),
            m_amData.get()));
    }

    void releaseAppManager()
    {
        if (m_amData) {
            bus().unregisterObject(
                QStringLiteral("/org/desktopspec/ApplicationManager1/deepin_2dmail"));
            m_amData.reset();
        }
        bus().unregisterService(QStringLiteral("org.desktopspec.ApplicationManager1"));
    }

    // 轮询等待条件成立(每次迭代处理事件循环), 超时返回 false
    template<typename Cond>
    bool waitFor(Cond &&cond, int timeoutMs = 5000)
    {
        QElapsedTimer timer;
        timer.start();
        while (!cond()) {
            if (timer.elapsed() >= timeoutMs)
                return false;
            QEventLoop loop;
            QTimer::singleShot(10, &loop, &QEventLoop::quit);
            loop.exec();
        }
        return true;
    }

    // 处理事件循环 ms 毫秒(用于确认"不会发生"的行为)
    static void pumpEvents(int ms)
    {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    }

    // 无参信号计数器: 连接后通过返回的指针对象断言触发次数
    template<typename Sender, typename Signal>
    QSharedPointer<int> countSignal(Sender *sender, Signal signal)
    {
        QSharedPointer<int> counter = QSharedPointer<int>::create(0);
        QObject::connect(sender, signal, sender, [counter] { ++*counter; },
                         Qt::DirectConnection);
        return counter;
    }

    FakeMailData *mailData() const { return m_mailData.get(); }
    FakeAppManagerData *amData() const { return m_amData.get(); }

private:
    PrivateSessionBus m_bus;
    std::unique_ptr<FakeMailData> m_mailData;
    std::unique_ptr<FakeAppManagerData> m_amData;
};

// scanComplete 信号收集器
struct ScanCollector
{
    MailSnapshot snapshot;
    bool arrived = false;

    void arm(MailProber *prober)
    {
        QObject::connect(prober, &MailProber::scanComplete, prober,
                         [this](const MailSnapshot &snapshot) {
                             arrived = true;
                             this->snapshot = snapshot;
                         });
    }
};

#endif   // DSPUT_TEST_UTILS_H
