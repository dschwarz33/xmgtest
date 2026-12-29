#pragma once
#include "tunedconfig.hpp"
#include "editor_memo.hpp"
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

namespace ktc {
namespace tuned {
// Keep the draft selector small and bound serialized data below maxBytes.
inline constexpr int maxDrafts=32;
// Version of the local draft collection. TuneD files use their own INI syntax.
inline constexpr int schema=1;
struct Draft {
    QString name,base,governor,epp,boost;
    bool operator==(const Draft &) const=default;
};
using Drafts=QMap<QString,Draft>;
[[nodiscard]] QByteArray render(const Draft &draft);
[[nodiscard]] Drafts load(QString &error);
[[nodiscard]] QString save(const Drafts &expected,const Drafts &updated);
[[nodiscard]] QString exportNew(const QString &folder,const Draft &draft);
}
class TunedEditor final : public QWidget {
public:
    explicit TunedEditor(QWidget *parent=nullptr,QString inspectionRoot={});
    ~TunedEditor() override;
    void setProfile(const QString &profile);
protected:
    void showEvent(QShowEvent *event) override;
private:
    QComboBox *names_,*base_,*governor_,*epp_,*boost_;
    QLabel *mapping_,*active_,*defaults_,*status_;
    QLineEdit *name_;
    QPlainTextEdit *preview_;
    QPushButton *save_,*remove_,*export_,*refresh_;
    QString profile_;
    tuned::Drafts drafts_;
    tuned::Snapshot snapshot_;
    bool loaded_=false,reading_=false,exporting_=false,storageOk_=false;
    const QString inspectionRoot_;
    detail::EditorMemo memo_{"editor/tuned-v1"};
    [[nodiscard]] QString basis(const QString &base) const;
    [[nodiscard]] QJsonObject formData() const;
    void restoreForm();
    void fill(const tuned::Draft &selected);
    void inspect();
    void updateMapping();
    void select();
    void populate(const QString &selected);
    void persist(bool remove);
    void updatePreview();
    void exportFile();
    [[nodiscard]] tuned::Draft draft() const;
};
}
