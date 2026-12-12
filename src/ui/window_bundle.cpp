#include "store_window.h"
#include "adaptive_ui.h"
#include <QAbstractButton>
#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSaveFile>
#include <QVBoxLayout>
#include <algorithm>
#include <stdexcept>
namespace nh::ui {
namespace {
QString s(const std::string& value) { return QString::fromStdString(value); }
bool actionable(const RestoreItem& item) {
    return item.status == RestoreStatus::Install || item.status == RestoreStatus::UpgradeAvailable;
}
}
void StoreWindow::bundleControls() {
    const bool compact = page_ == "myapps";
    if (!compact)
        body_->addWidget(text(tr("Move your app collection", "迁移应用收藏"), "heading"));
    auto* privacy = text(tr("Export app IDs and collection preferences only. Personal files, credentials, paths and download links stay on this computer.",
                            "仅导出应用标识和目录偏好。个人文件、凭据、路径和下载链接留在本机。"), "muted");
    privacy->setObjectName("bundle_privacy");
    if (compact)
        privacy->deleteLater();
    else
        body_->addWidget(privacy);
    auto* actions = new QWidget;
    auto* row = new FlowLayout(actions);
    body_->addWidget(actions);
    for (const bool exporting : {true, false}) {
        auto* b = new QPushButton(exporting ? tr("Export app list…", "导出应用清单…")
                                           : tr("Import app list…", "导入应用清单…"));
        b->setObjectName(exporting ? "export_bundle" : "import_bundle");
        b->setEnabled(catalogValid_ && !loading_ && !bundleBusy_ && !updating_ && bundlePending_.empty());
        row->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, exporting] { chooseBundle(exporting); });
    }
}
void StoreWindow::chooseBundle(bool exporting) {
    if (bundleDialog_ || bundleBusy_ || !catalogValid_ || loading_ || updating_ || !bundlePending_.empty())
        return;
    auto* dialog = new QFileDialog(this, exporting ? tr("Export app list", "导出应用清单")
                                                  : tr("Import app list", "导入应用清单"));
    dialog->setObjectName(exporting ? "bundle_export_destination" : "bundle_import_source");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setOption(QFileDialog::DontUseNativeDialog);
    dialog->setOption(QFileDialog::DontConfirmOverwrite);
    dialog->setAcceptMode(exporting ? QFileDialog::AcceptSave : QFileDialog::AcceptOpen);
    dialog->setFileMode(exporting ? QFileDialog::AnyFile : QFileDialog::ExistingFile);
    dialog->setSupportedSchemes({"file"});
    dialog->setDirectory(QFileInfo(preferencesFile_).absolutePath());
    dialog->setNameFilter(tr("App list JSON (*.json)", "应用清单 JSON (*.json)"));
    dialog->setDefaultSuffix("json");
    dialog->setLabelText(QFileDialog::LookIn, tr("Location:", "位置："));
    dialog->setLabelText(QFileDialog::FileName, tr("File name:", "文件名："));
    dialog->setLabelText(QFileDialog::FileType, tr("File type:", "文件类型："));
    dialog->setLabelText(QFileDialog::Accept, exporting ? tr("Save", "保存") : tr("Open", "打开"));
    dialog->setLabelText(QFileDialog::Reject, tr("Cancel", "取消"));
    if (exporting)
        dialog->selectFile("nixharbor-apps.json");
    bundleDialog_ = dialog;
    connect(dialog, &QFileDialog::rejected, this, [this] { bundleDialog_.clear(); });
    connect(dialog, &QFileDialog::accepted, this, [this, dialog, exporting] {
        bundleDialog_.clear();
        const auto urls = dialog->selectedUrls();
        if (urls.size() != 1 || !urls.front().isLocalFile() || !urls.front().host().isEmpty() ||
            !QFileInfo(urls.front().toLocalFile()).isAbsolute()) {
            bundleMessage(false, exporting);
            return;
        }
        const auto path = urls.front().toLocalFile();
        if (!exporting) {
            previewBundle(path);
            return;
        }
        if (!QFileInfo::exists(path) && !QFileInfo(path).isSymLink()) {
            saveBundleFile(path);
            return;
        }
        auto* box = new QMessageBox(QMessageBox::Question, tr("Replace app list?", "替换应用清单？"),
                                    tr("Replace the selected local file with your app list?", "用应用清单替换所选本地文件吗？"),
                                    QMessageBox::Save | QMessageBox::Cancel, this);
        box->setObjectName("bundle_replace");
        box->setAttribute(Qt::WA_DeleteOnClose);
        localizeMessageBox(box, zh_);
        box->button(QMessageBox::Save)->setText(tr("Replace", "替换"));
        box->setDefaultButton(QMessageBox::Cancel);
        box->setEscapeButton(QMessageBox::Cancel);
        bundleDialog_ = box;
        connect(box, &QMessageBox::finished, this, [this, box, path] {
            bundleDialog_.clear();
            if (box->clickedButton() == box->button(QMessageBox::Save))
                saveBundleFile(path);
        });
        box->open();
    });
    dialog->open();
}
void StoreWindow::saveBundleFile(const QString& destination) {
    bundleBusy_ = true;
    auto catalog = api_.catalog;
    auto installed = api_.installed;
    const auto region = region_;
    run([catalog, installed, destination, region] {
        const auto verified = catalog();
        const auto json = serializeBundle(makeBundle(verified, installed(), region, QDateTime::currentSecsSinceEpoch()));
        if (QFileInfo(destination).isSymLink())
            throw std::runtime_error("Refusing symlink destination");
        QSaveFile file(destination);
        file.setDirectWriteFallback(false);
        if (!file.open(QIODevice::WriteOnly) || file.write(json.data(), json.size()) != qint64(json.size()) || !file.commit())
            throw std::runtime_error("App list could not be saved");
    }, [this](QString failure) {
        bundleBusy_ = false;
        render();
        bundleMessage(failure.isEmpty(), true);
    });
}
void StoreWindow::previewBundle(const QString& source) {
    if (bundleBusy_)
        return;
    bundleBusy_ = true;
    auto bundle = std::make_shared<Bundle>();
    auto plan = std::make_shared<RestorePlan>();
    auto verified = std::make_shared<Catalog>();
    auto catalog = api_.catalog;
    auto installed = api_.installed;
    run([source, bundle, plan, verified, catalog, installed] {
        *bundle = loadBundle(source.toStdString());
        *verified = catalog();
        *plan = planRestore(*bundle, *verified, installed());
    }, [this, bundle, plan, verified](QString failure) {
        bundleBusy_ = false;
        if (!failure.isEmpty()) {
            bundleMessage(false, false);
            return;
        }
        showBundlePreview(*bundle, *plan, *verified);
    });
}
void StoreWindow::showBundlePreview(const Bundle& bundle, const RestorePlan& plan, const Catalog& verified) {
    auto* dialog = new QDialog(this);
    dialog->setObjectName("bundle_preview");
    dialog->setWindowTitle(tr("Review app restore", "预览应用恢复"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::WindowModal);
    dialog->resize(600, 680);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(20, 20, 20, 20);
    layout->addWidget(text(tr("Review every app before restoring", "恢复前请逐项确认"), "heading"));
    layout->addWidget(text(tr("Apps come from the current verified collection. Existing apps are kept; personal data is never imported.",
                              "应用来自当前已验证目录，保留现有应用；不会导入个人数据。"), "muted"));
    const auto location = plan.mirrorPreference == Region::China ? tr("Mainland China", "中国大陆")
                          : plan.mirrorPreference == Region::Global ? tr("Global", "全球") : tr("Automatic", "自动选择");
    layout->addWidget(text(tr("Download location: %1", "下载地区：%1").arg(location), "muted"));
    if (!plan.warnings.empty())
        layout->addWidget(text(tr("Collection or computer differs. This preview uses current availability and versions.",
                                  "目录或电脑不同，以下预览采用当前可用状态和版本。"), "muted"));
    auto* area = new QScrollArea;
    area->setWidgetResizable(true);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget;
    auto* rows = new QVBoxLayout(content);
    rows->setContentsMargins(8, 8, 12, 8);
    std::vector<std::pair<std::string, QCheckBox*>> consents;
    int count = 0;
    for (const auto& item : plan.items) {
        auto* row = new QWidget;
        row->setObjectName("bundle_item_" + s(item.appId));
        auto* entry = new QVBoxLayout(row);
        entry->setContentsMargins(8, 8, 8, 8);
        auto found = std::find_if(verified.apps.begin(), verified.apps.end(), [&](const App& app) { return app.appId == item.appId; });
        const auto name = found == verified.apps.end() ? s(item.appId)
                           : s(zh_ && !found->nameZh.empty() ? found->nameZh : found->nameEn);
        entry->addWidget(text(name == s(item.appId) ? name : name + " · " + s(item.appId), "heading"));
        QString status;
        switch (item.status) {
        case RestoreStatus::Install:
            status = tr("Install version %1", "安装版本 %1").arg(s(item.catalogVersion)); break;
        case RestoreStatus::UpgradeAvailable:
            status = tr("Update %1 → %2", "更新 %1 → %2").arg(s(item.installedVersion), s(item.catalogVersion)); break;
        case RestoreStatus::AlreadyInstalled:
            status = tr("Skip · Already installed (%1)", "跳过 · 已安装（%1）").arg(s(item.installedVersion)); break;
        case RestoreStatus::UnavailableInCatalog:
            status = tr("Skip · Unavailable in the current collection or on this computer", "跳过 · 当前目录或本机暂不可用"); break;
        }
        auto* label = text(status, "muted");
        label->setObjectName("bundle_status_" + s(item.appId));
        entry->addWidget(label);
        if (actionable(item)) {
            ++count;
            if (item.requiresConsent) {
                auto* consent = new QCheckBox(tr("I agree to the publisher terms for this app", "我同意此应用的发布者条款"));
                consent->setObjectName("bundle_consent_" + s(item.appId));
                // A bounded label above the checkbox wraps long licensing metadata.
                if (found != verified.apps.end())
                    entry->addWidget(text(s(found->license) + "\n" + s(found->redistribution), "muted"));
                QUrl terms;
                if (item.appId == "qq")
                    terms = QUrl("https://zc.qq.com/chs/agreement1_chs.html");
                else if (item.appId == "wechat")
                    terms = QUrl("https://weixin.qq.com/cgi-bin/readtemplate?lang=zh_CN&t=weixin_agreement&s=default");
                if (!terms.isEmpty()) {
                    const auto accent = appearanceColors(property("resolvedAppearance").toString() == "dark").accent.name();
                    const auto title = tr("Read publisher terms", "阅读发布者条款");
                    auto* link = text(QString("<a href=\"%1\" style=\"color:%2; text-decoration:underline\">%3</a>")
                                          .arg(terms.toString().toHtmlEscaped(), accent, title), "muted");
                    link->setObjectName("bundle_terms_" + s(item.appId));
                    link->setTextFormat(Qt::RichText);
                    link->setTextInteractionFlags(Qt::TextBrowserInteraction);
                    link->setFocusPolicy(Qt::StrongFocus);
                    link->setAccessibleName(title);
                    link->setOpenExternalLinks(false);
                    connect(link, &QLabel::linkActivated, dialog, [terms] { QDesktopServices::openUrl(terms); });
                    entry->addWidget(link);
                }
                entry->addWidget(consent);
                consents.emplace_back(item.appId, consent);
            }
        }
        rows->addWidget(row);
    }
    if (plan.items.empty())
        rows->addWidget(text(tr("This app list is empty. Nothing will be changed.", "应用清单为空，不会更改任何应用。"), "muted"));
    rows->addStretch();
    area->setWidget(content);
    layout->addWidget(area, 1);
    auto* actions = new QDialogButtonBox;
    auto* apply = actions->addButton(tr("Restore %1 apps", "恢复 %1 个应用").arg(count), QDialogButtonBox::AcceptRole);
    apply->setObjectName("bundle_apply");
    auto* cancel = actions->addButton(tr("Cancel", "取消"), QDialogButtonBox::RejectRole);
    cancel->setObjectName("bundle_cancel");
    layout->addWidget(actions);
    auto update = [this, apply, count, consents] {
        apply->setEnabled(bool(api_.installVerified) && count > 0 && std::all_of(consents.begin(), consents.end(), [](const auto& consent) { return consent.second->isChecked(); }));
    };
    update();
    for (const auto& [id, checkbox] : consents)
        connect(checkbox, &QCheckBox::toggled, dialog, update);
    connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    apply->setAutoDefault(false);
    cancel->setDefault(true);
    connect(apply, &QPushButton::clicked, dialog, [this, dialog, apply, bundle, plan, verified, consents] {
        apply->setEnabled(false);
        std::set<std::string> accepted;
        for (const auto& [id, checkbox] : consents)
            if (checkbox->isChecked())
                accepted.insert(id);
        // This complete per-app preview is the final confirmation. Its primary
        // action starts restore once; closing the dialog submits nothing.
        dialog->accept();
        bundleDialog_.clear();
        applyBundle(bundle, accepted, plan, verified);
    });
    bundleDialog_ = dialog;
    connect(dialog, &QDialog::finished, this, [this] { bundleDialog_.clear(); });
    dialog->open();
}
void StoreWindow::bundleMessage(bool success, bool exporting) {
    auto* box = new QMessageBox(success ? QMessageBox::Information : QMessageBox::Warning,
                                exporting ? tr("Export app list", "导出应用清单") : tr("Import app list", "导入应用清单"),
                                success ? tr("App list saved. Personal data was excluded.", "应用清单已保存，未包含个人数据。")
                                        : tr("Could not use this app list. Choose a valid local JSON file and try again.", "无法使用此应用清单，请选择有效的本地 JSON 文件后重试。"),
                                QMessageBox::Ok, this);
    box->setObjectName("bundle_result");
    box->setAttribute(Qt::WA_DeleteOnClose);
    localizeMessageBox(box, zh_);
    bundleDialog_ = box;
    connect(box, &QMessageBox::finished, this, [this] { bundleDialog_.clear(); });
    box->open();
}
} // namespace nh::ui
