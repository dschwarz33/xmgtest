#pragma once
#include "gaming_worker.hpp"
#include <QJsonObject>
#include <QWidget>
#include <functional>
#include <memory>

class QBoxLayout;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;
class QTableWidget;

namespace ktc::gaming {
class NetworkStrip;
class Page final:public QWidget {
public:
    explicit Page(std::shared_ptr<netdiag::Feed> feed,QWidget *parent=nullptr);
    ~Page() override;
    std::function<void()> openDiagnostics,openModes;
    void shutdown();
    [[nodiscard]] bool settled() const;
    [[nodiscard]] bool uncertain() const;
    // GUI thread. Reads a snapshot only, without profile names or identifiers.
    [[nodiscard]] QJsonObject consoleStatus() const;
    // A mode borrows the worker exclusively. Existing automatic preferences
    // remain untouched and are resumed when the mode releases the slot.
    bool reserveModes();
    bool runMode(const Options &options);
    void stopMode();
    void releaseModes();
    bool readyForMode();
private:
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void stopPreview();
    void showMetrics(const Status &snapshot,bool live,bool idle);
    void showEntries(const QList<Entry> &entries,bool preview);
    void toggle();
    void begin(const Options &options);
    void refresh();
    void loadProfiles();
    void edited();
    void flushDraft();
    [[nodiscard]] Options selection() const;
    std::shared_ptr<netdiag::Feed> feed_;
    std::unique_ptr<Worker> worker_;
    Status last_;
    Timeline preview_;
    netdiag::LocalLink link_;
    QList<Entry> previewEvents_,displayed_;
    QString probeNotice_;
    NetworkStrip *strip_;
    QBoxLayout *columns_;
    QPushButton *overview_;
    QLabel *eventSource_,*empty_,*response_,*quality_;
    quint64 ticket_=0;
    QCheckBox *measure_;
    QLabel *monitor_;
    Options approved_;
    bool reserved_=false;
    std::optional<Options> resume_;
    QList<ProfileChoice> choices_;
    bool listed_=false;
    bool closing_=false,stopping_=false,busy_=false,saveFailed_=false;
    bool listing_=false,dirty_=false,draftFailed_=false;
    QWidget *standalone_;
    QComboBox *mode_,*profile_;
    QLineEdit *game_;
    QCheckBox *probe_,*guard_,*switch_;
    QPushButton *button_,*reload_;
    QLabel *phase_,*guardState_,*counts_,*spikes_,*nearby_,*notice_,*gameLabel_,*profileState_;
    QTimer *timer_,*draftTimer_;
    QTableWidget *table_;
};
}
