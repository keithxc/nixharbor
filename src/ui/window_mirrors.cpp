#include "store_window.h"
#include "adaptive_ui.h"
#include <QAbstractButton>
#include <QComboBox>
#include <QDateTime>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
namespace nh::ui {
namespace {
template<class T> T* visibleChild(QWidget* root, const char* name) {
    for (auto* child : root->findChildren<T*>(name))
        if (child->isVisibleTo(root)) return child;
    return nullptr;
}
QString s(const std::string& value) { return QString::fromStdString(value); }
QString rate(double value, bool zh, int decimals = 2) {
    if (!std::isfinite(value) || value <= 0) return zh ? "暂无数据" : "No data";
    const auto divisor = value >= 1000000 ? 1000000. : value >= 1000 ? 1000. : 1.;
    const auto unit = value >= 1000000 ? (zh ? " MB/秒" : " MB/s")
                      : value >= 1000 ? (zh ? " kB/秒" : " kB/s") : (zh ? " 字节/秒" : " B/s");
    const QLocale locale(zh ? "zh_CN" : "en_US");
    return locale.toString(value / divisor, value < 1 ? 'g' : 'f', value < 1 ? 3 : decimals) + unit;
}
QPushButton* action(const QString& label, const char* name, QVBoxLayout* layout, QObject* owner,
                    std::function<void()> fn) {
    auto* button = new QPushButton(label);
    button->setObjectName(name);
    layout->addWidget(button);
    QObject::connect(button, &QPushButton::clicked, owner, std::move(fn));
    return button;
}
}
void StoreWindow::probeControls(const App& app) {
    body_->addWidget(text(page_ == "settings"
        ? tr("Compare Mainland China and Global sources together. The result is a suggestion for your next download.",
             "同时比较中国大陆和全球来源，为下次下载提供地区建议。")
        : tr("Check source reachability, latency and download speed for this app using the selected download location.",
             "使用所选下载地区，检测此应用来源的连通性、延迟和下载速度。"), "muted"));
    auto* result = text(probeResults_.isEmpty() ? tr("No checks yet.", "尚未检测。") : latestCheck_ ? measuredResults() : probeResults_, "muted");
    result->setObjectName("probe_results");
    body_->addWidget(result);
    auto* start =
        action(page_ == "settings" ? tr("Test mirrors && recommend", "一键测速并推荐") : tr("Check connection", "检测连接"),
               "probe", body_, this, [this, app] { probe(app, page_ == "settings"); });
    start->setProperty("probeAvailable", artifactFor(app, hostArch()) != nullptr);
    start->setEnabled(!probing_ && bool(api_.probe) && start->property("probeAvailable").toBool());
    auto* stop = action(tr("Stop checking", "停止检测"), "stop_probe", body_, this, [this] {
        probeWorker_.request_stop();
        if (auto* l = visibleChild<QLabel>(root_, "probe_results"))
            l->setText(tr("Stopping…", "正在停止…"));
    });
    stop->setEnabled(probing_);
    auto* summary = text(recommendationSummary(), "muted");
    summary->setObjectName("recommendation_summary");
    body_->addWidget(summary);
    auto* apply = action(tr("Apply recommendation", "采用推荐地区"), "apply_recommendation", body_, this,
                         [this] { applyRecommendation(); });
    apply->setEnabled(!probing_ && probeHistory_.recommended && *probeHistory_.recommended != region_);
}
void StoreWindow::probe(const App& app, bool recommend) {
    if (probing_)
        return;
    if (probeWorker_.joinable())
        probeWorker_.join();
    const auto* artifact = artifactFor(app, hostArch());
    if (!artifact)
        return;
    QPointer<QLabel> label = visibleChild<QLabel>(root_, "probe_results");
    const auto region = region_;
    const auto location = region == Region::China    ? tr("Mainland China", "中国大陆")
                          : region == Region::Global ? tr("Global", "全球")
                                                     : tr("Automatic", "自动选择");
    const auto context =
        tr("App: %1 · Region: %2", "应用：%1 · 地区：%2")
            .arg(s(zh_ && !app.nameZh.empty() ? app.nameZh : app.nameEn) + " (" + s(app.appId) + ")",
                 location);
    if (label)
        label->setText(context + "\n" + tr("Checking your connection…", "正在检测连接…"));
    if (auto* b = visibleChild<QPushButton>(root_, "probe"))
        b->setEnabled(false);
    if (auto* b = visibleChild<QPushButton>(root_, "stop_probe"))
        b->setEnabled(true);
    for (auto* button : root_->findChildren<QPushButton*>("apply_recommendation"))
        button->setEnabled(false);
    probing_ = true;
    auto fn = api_.probe;
    auto alive = alive_;
    probeWorker_ =
        std::jthread([this, fn, alive, region, label, context, recommend, id = app.appId, a = *artifact](std::stop_token stop) {
            std::vector<Probe> results;
            QString failure;
            try {
                results = fn(a, recommend ? Region::Auto : region, stop);
            } catch (const std::exception& e) {
                failure = QString::fromUtf8(e.what());
            } catch (...) {
                failure = "Connection check failed";
            }
            if (alive->load())
                QMetaObject::invokeMethod(
                    this,
                    [this, alive, label, context, id, region, results, failure, recommend, a, cancelled = stop.stop_requested()] {
                        if (!alive->load())
                            return;
                        probing_ = false;
                        if (auto* b = visibleChild<QPushButton>(root_, "probe"))
                            b->setEnabled(bool(api_.probe) && b->property("probeAvailable").toBool());
                        if (auto* b = visibleChild<QPushButton>(root_, "stop_probe"))
                            b->setEnabled(false);
                        if (!cancelled) {
                            if (failure.isEmpty()) {
                                latestCheck_ = MirrorCheck{id, region, results};
                                regionalResults_ = recommend;
                            } else
                                latestCheck_.reset();
                            probeHistory_.completedAt = QDateTime::currentSecsSinceEpoch();
                            probeHistory_.recommended = failure.isEmpty() ? recommendRegion(a, results) : std::nullopt;
                            persistProbeHistory();
                            updateMirrorSummary();
                        }
                        for (auto* button : root_->findChildren<QPushButton*>("apply_recommendation"))
                            button->setEnabled(probeHistory_.recommended && *probeHistory_.recommended != region_);
                        for (auto* summary : root_->findChildren<QLabel*>("recommendation_summary"))
                            summary->setText(recommendationSummary());
                        auto present = [this, label](const QString& result) {
                            probeResults_ = result;
                            if (label) label->setText(result);
                            else if (page_ == "settings")
                                if (auto* current = visibleChild<QLabel>(root_, "probe_results")) current->setText(result);
                        };
                        if (cancelled) {
                            present(context + "\n" + tr("Check stopped.", "检测已停止。"));
                            return;
                        }
                        if (!failure.isEmpty()) {
                            present(context + "\n" + tr("Could not check sources. Please try again.", "暂时无法检测来源，请重试。"));
                            return;
                        }
                        present(measuredResults());
                    },
                    Qt::QueuedConnection);
        });
}

QString StoreWindow::measuredResults() const {
    if (!latestCheck_) return probeResults_;
    const auto& check = *latestCheck_;
    const auto app = std::find_if(catalog_.apps.begin(), catalog_.apps.end(), [&](const App& a) { return a.appId == check.appId; });
    const auto* artifact = app == catalog_.apps.end() ? nullptr : artifactFor(*app, hostArch());
    const auto location = check.region == Region::China ? tr("Mainland China", "中国大陆")
                          : check.region == Region::Global ? tr("Global", "全球") : tr("Automatic", "自动选择");
    const auto name = app == catalog_.apps.end() ? s(check.appId) : s(zh_ && !app->nameZh.empty() ? app->nameZh : app->nameEn) + " (" + s(check.appId) + ")";
    QStringList lines{(regionalResults_ ? tr("App: %1 · Selected location: %2", "应用：%1 · 已选地区：%2")
                                        : tr("App: %1 · Region: %2", "应用：%1 · 地区：%2")).arg(name, location)};
    if (regionalResults_ && artifact) {
        for (const auto candidate : {Region::China, Region::Global}) {
            const auto& urls = candidate == Region::China ? artifact->cn : artifact->global;
            long latency = 0;
            double speed = 0;
            int reachable = 0;
            for (const auto& p : check.results)
                if (p.reachable && std::any_of(urls.begin(), urls.end(), [&](const auto& url) { return sameProbeEndpoint(url, p.url); })) {
                    if (!reachable || p.milliseconds < latency) latency = p.milliseconds;
                    speed = std::max(speed, p.bytesPerSecond);
                    ++reachable;
                }
            const auto region = candidate == Region::China ? tr("Mainland China", "中国大陆") : tr("Global", "全球");
            lines << (reachable
                ? tr("%1: %2 reachable · Best latency %3 ms · Best download %4", "%1：%2 个可连接 · 最低延迟 %3 毫秒 · 最快下载 %4")
                      .arg(region).arg(reachable).arg(latency).arg(rate(speed, zh_))
                : tr("%1: No reachable sources", "%1：暂无可连接来源").arg(region));
        }
    } else {
        for (const auto& p : check.results)
            lines << s(p.url) + "  ·  " + (p.reachable
                ? tr("Available · %1 ms · %2", "可连接 · %1 毫秒 · %2").arg(p.milliseconds).arg(rate(p.bytesPerSecond, zh_, 1))
                : tr("Unavailable", "暂不可用"));
        if (check.results.empty())
            lines << tr("No sources available for this location.", "此地区暂无可用来源。");
    }
    return lines.join("\n");
}

QString StoreWindow::recommendationSummary() const {
    if (!probeHistory_.completedAt)
        return tr("Test both regions together to compare latency and download speed. Your download location stays unchanged until you apply a recommendation.",
                  "同时检测两个地区的延迟和下载速度。应用推荐前，下载地区保持您的选择。");
    const auto time = QLocale(zh_ ? "zh_CN" : "en_US").toString(
        QDateTime::fromSecsSinceEpoch(probeHistory_.completedAt).toLocalTime(), QLocale::ShortFormat);
    const auto result = probeHistory_.recommended
        ? tr("Recommended: %1", "推荐地区：%1").arg(*probeHistory_.recommended == Region::China ? tr("Mainland China", "中国大陆") : tr("Global", "全球"))
        : tr("No recommendation. Try testing again.", "暂无推荐，请重新测速。");
    return tr("Last completed test: %1", "上次完成测速：%1").arg(time) + "\n" + result;
}
void StoreWindow::persistProbeHistory() {
    QSettings prefs(preferencesFile_, QSettings::IniFormat);
    prefs.setValue("mirror/completedAt", static_cast<qlonglong>(probeHistory_.completedAt));
    prefs.setValue("mirror/recommended", probeHistory_.recommended ? int(*probeHistory_.recommended) : -1);
    prefs.sync();
    if (prefs.status() != QSettings::NoError)
        error(tr("Could not save your preferences.", "无法保存设置。"));
}
void StoreWindow::applyRecommendation() {
    if (probing_ || !probeHistory_.recommended || *probeHistory_.recommended == region_ || recommendationDialog_)
        return;
    const auto recommended = *probeHistory_.recommended;
    auto apply = [this, recommended] {
        region_ = recommended;
        savePreference("region", int(region_));
        if (page_ == "settings") render();
    };
    if (region_ == Region::Auto) {
        apply();
        return;
    }
    auto* box = new QMessageBox(QMessageBox::Question, tr("Change download location?", "更改下载地区？"),
                                tr("Replace your selected download location with %1? This applies to the next download.", "将您选择的下载地区改为%1？从下一次下载生效。")
                                    .arg(recommended == Region::China ? tr("Mainland China", "中国大陆") : tr("Global", "全球")),
                                QMessageBox::Yes | QMessageBox::Cancel, this);
    box->setObjectName("apply_recommendation_confirmation");
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->button(QMessageBox::Yes)->setText(tr("Apply recommendation", "采用推荐地区"));
    box->button(QMessageBox::Cancel)->setText(tr("Keep my selection", "保留当前选择"));
    box->setDefaultButton(QMessageBox::Cancel);
    box->setEscapeButton(QMessageBox::Cancel);
    recommendationDialog_ = box;
    connect(box, &QMessageBox::finished, this, [this, box, apply] {
        recommendationDialog_.clear();
        if (box->standardButton(box->clickedButton()) == QMessageBox::Yes) apply();
    });
    box->open();
}
} // namespace nh::ui
