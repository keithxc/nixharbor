#include "store_window.h"
#include "adaptive_ui.h"
#include <QAbstractButton>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QUrl>
#include <stdexcept>
#include <utility>
namespace nh::ui {
QString StoreWindow::mirrorSummary() const {
    if (!latestCheck_)
        return tr("Run a connection check to include mirror data in the report.",
                  "先检测连接，即可在报告中看到镜像数据。");
    const auto region = latestCheck_->region;
    const auto location = region == Region::China    ? tr("Mainland China", "中国大陆")
                          : region == Region::Global ? tr("Global", "全球")
                                                     : tr("Automatic", "自动选择");
    const auto context = tr("Last completed check · %1 · %2",
                            "上次检测 · %1 · %2")
                             .arg(QString::fromStdString(latestCheck_->appId), location);
    int reachable = 0;
    long fastest = 0;
    for (const auto& p : latestCheck_->results)
        if (p.reachable) {
            if (!reachable || p.milliseconds < fastest)
                fastest = p.milliseconds;
            ++reachable;
        }
    const auto locale = QLocale(zh_ ? "zh_CN" : "en_US");
    return context + "\n" +
           tr("Mirrors: %1/%2 reachable · Best latency: %3", "镜像：%1/%2 可连接 · 最低延迟：%3")
               .arg(locale.toString(reachable))
               .arg(locale.toString(static_cast<qulonglong>(latestCheck_->results.size())))
               .arg(reachable ? tr("%1 ms", "%1 毫秒").arg(locale.toString(static_cast<qlonglong>(fastest)))
                              : tr("No data", "暂无数据"));
}
void StoreWindow::updateMirrorSummary() {
    for (auto* label : findChildren<QLabel*>("mirror_summary"))
        if (label->isVisibleTo(this))
            label->setText(mirrorSummary());
}
void StoreWindow::exportDiagnostics() {
    if (diagnosticsSaving_ || diagnosticsDialog_ || !api_.diagnostics)
        return;
    auto* dialog = new QFileDialog(this, tr("Export diagnostics", "导出诊断信息"));
    dialog->setObjectName("diagnostics_destination");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setOption(QFileDialog::DontUseNativeDialog);
    // Confirm replacement ourselves so the consent and its safe default are localized.
    dialog->setOption(QFileDialog::DontConfirmOverwrite);
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setFileMode(QFileDialog::AnyFile);
    dialog->setSupportedSchemes({"file"});
    dialog->setNameFilter(tr("JSON files (*.json)", "JSON 文件 (*.json)"));
    dialog->setDefaultSuffix("json");
    dialog->selectFile("nixharbor-diagnostics.json");
    dialog->setLabelText(QFileDialog::LookIn, tr("Save in:", "保存到："));
    dialog->setLabelText(QFileDialog::FileName, tr("File name:", "文件名："));
    dialog->setLabelText(QFileDialog::FileType, tr("File type:", "文件类型："));
    dialog->setLabelText(QFileDialog::Accept, tr("Save", "保存"));
    dialog->setLabelText(QFileDialog::Reject, tr("Cancel", "取消"));
    diagnosticsDialog_ = dialog;
    connect(dialog, &QFileDialog::rejected, this, [this] { diagnosticsDialog_.clear(); });
    connect(dialog, &QFileDialog::accepted, this, [this, dialog] {
        const auto urls = dialog->selectedUrls();
        diagnosticsDialog_.clear();
        if (urls.size() != 1 || !urls.front().isLocalFile() || !urls.front().host().isEmpty() ||
            !QFileInfo(urls.front().toLocalFile()).isAbsolute()) {
            diagnosticsMessage(false);
            return;
        }
        const auto destination = urls.front().toLocalFile();
        const QFileInfo file(destination);
        if (!file.exists() && !file.isSymLink()) {
            saveDiagnostics(destination);
            return;
        }
        auto* box = new QMessageBox(QMessageBox::Question, tr("Replace existing file?", "替换现有文件？"),
                                   tr("Replace the selected file with diagnostics?",
                                      "要用诊断信息替换所选文件吗？"),
                                   QMessageBox::Save | QMessageBox::Cancel, this);
        box->setObjectName("diagnostics_replace");
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->button(QMessageBox::Save)->setText(tr("Replace", "替换"));
        box->button(QMessageBox::Cancel)->setText(tr("Cancel", "取消"));
        box->setDefaultButton(QMessageBox::Cancel);
        box->setEscapeButton(QMessageBox::Cancel);
        diagnosticsDialog_ = box;
        connect(box, &QMessageBox::finished, this, [this, box, destination] {
            diagnosticsDialog_.clear();
            if (box->standardButton(box->clickedButton()) == QMessageBox::Save)
                saveDiagnostics(destination);
        });
        box->open();
    });
    dialog->open();
}
void StoreWindow::saveDiagnostics(const QString& destination) {
    if (diagnosticsSaving_ || !api_.diagnostics)
        return;
    diagnosticsSaving_ = true;
    updateDiagnosticsAction();
    // Snapshot only verified metadata and the actual last completed check on the UI thread.
    // The worker owns values and a callback copy; it never accesses this or any widgets.
    auto catalog = catalogValid_ && !loading_ ? catalog_ : Catalog{};
    auto check = latestCheck_;
    auto fn = api_.diagnostics;
    const auto history = probeHistory_;
    run(
        [fn = std::move(fn), history, catalog = std::move(catalog), check = std::move(check), destination] {
            const auto json = fn(catalog, check, history);
            QSaveFile file(destination);
            file.setDirectWriteFallback(false);
            if (!file.open(QIODevice::WriteOnly) ||
                file.write(json.data(), static_cast<qint64>(json.size())) != static_cast<qint64>(json.size())) {
                file.cancelWriting();
                throw std::runtime_error("Diagnostics write failed");
            }
            if (!file.commit())
                throw std::runtime_error("Diagnostics commit failed");
        },
        [this](QString failure) {
            diagnosticsSaving_ = false;
            updateDiagnosticsAction();
            // Serializer exceptions, paths and payloads never enter the visible result.
            diagnosticsMessage(failure.isEmpty());
        });
}
void StoreWindow::updateDiagnosticsAction() {
    for (auto* button : root_->findChildren<QPushButton*>("export_diagnostics"))
        if (button->isVisibleTo(root_))
            button->setEnabled(bool(api_.diagnostics) && !diagnosticsSaving_);
}

void StoreWindow::diagnosticsMessage(bool success) {
    auto* box = new QMessageBox(success ? QMessageBox::Information : QMessageBox::Warning,
                               tr("Export diagnostics", "导出诊断信息"),
                               success ? tr("Diagnostics saved.", "诊断信息已保存。")
                                       : tr("Could not save diagnostics. Choose a writable local file and try again.",
                                            "无法保存诊断信息。请选择可写的本地文件后重试。"),
                               QMessageBox::Ok, this);
    box->setObjectName("diagnostics_result");
    box->setAttribute(Qt::WA_DeleteOnClose);
    localizeMessageBox(box, zh_);
    diagnosticsDialog_ = box;
    connect(box, &QMessageBox::finished, this, [this] { diagnosticsDialog_.clear(); });
    box->open();
}
} // namespace nh::ui
