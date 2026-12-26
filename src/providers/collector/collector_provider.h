#pragma once
#include "../../core/provider.h"
#include "../../ui/widgets.h"
#include <ArduinoJson.h>

// Reads one account's quota from a TURMO collector, a machine on the LAN (or
// behind Cloudflare Access) that already holds the vendor credentials and
// answers with one normalised shape for Claude, Codex and Antigravity.
//
// One instance is one (collector, account id) pair. The device only stores
// the relay token, never a vendor credential. Discovery returns metadata
// only; the numbers for an account are requested when it is on screen.
//
// The last good answer is kept on LittleFS, so a restart or an unreachable
// collector shows greyed-out numbers with their age, not an empty screen.
class CollectorProvider : public Provider {
public:
    const char* typeId()   const override { return "collector"; }
    // The vendor behind the row, so the header reads the same as it would
    // for a direct account. "Collector" until one has been picked.
    const char* typeName() const override;
    uint16_t    accent()   const override;
    String      subLabel() const override;

    FetchResult refresh(time_t now) override;
    // Defers to the device cadence while things work, and backs off on its
    // own schedule while they do not.
    uint32_t    refreshIntervalMs() const override;
    bool        hasData() const override { return snap_.hasNumbers(); }
    void        show(const RenderCtx& ctx) override;

    void   loadSettings(const String& json) override;
    String saveSettings() const override;
    String formHtml() const override;
    bool   applyForm(const FormSource& form, String& err) override;

    bool supportsDiscovery() const override { return true; }
    bool discover(std::vector<Workspace>& out, String& err) override;
    void selectWorkspace(const Workspace& w) override;

    // The "credential" is the whole connection: URL, relay token and Access
    // pair, so moving the collector updates every row that uses it at once.
    String credentialId()   const override;
    String credentialHint() const override;
    String credentialSecret() const override;
    void   setCredential(const String& cred) override;

private:
    struct Window {
        String group;             // quota pool, empty when there is only one
        String label;             // "5h" / "weekly", or a model name in extras
        bool   known     = false; // false draws "--"
        double used      = 0;
        double remaining = 0;
        long   seconds   = 0;
        time_t resetsAt  = 0;
    };

    struct Snapshot {
        std::vector<Window> windows;   // grouped, 5h before weekly
        std::vector<Window> extras;
        bool        hasCredits = false;
        Ui::Balance credits;
        int         resetCredits = -1; // -1: not reported
        time_t      fetchedAt    = 0;  // when the collector got it, 0 unknown
        String      host;
        bool hasNumbers() const { return hasCredits || !windows.empty() || !extras.empty(); }
    };

    struct Section {
        String title;
        std::vector<const Window*> rows;
    };

    String      request(const String& path, int& status) const;
    FetchResult fail(FetchResult r, const String& error, const String& hint, bool retrySoon);

    static bool parseWindow(JsonVariantConst v, const char* nameKey, Window& out);
    static void parseAccount(JsonVariantConst a, Snapshot& out);
    static void completePairs(std::vector<Window>& windows);

    String snapshotPath() const;
    void   loadSnapshot();
    void   saveSnapshot(JsonVariantConst account);
    void   resetData();

    bool isLive(time_t now) const;
    int  statusHeight(const RenderCtx& ctx) const;
    void drawStatus(const RenderCtx& ctx, const String& page) const;
    void drawBig(const RenderCtx& ctx, int y, int h, const Window& w, bool live) const;
    void drawRow(const RenderCtx& ctx, int y, const Window& w, int labelW,
                 bool small, bool live) const;
    void drawSections(const RenderCtx& ctx, int top, bool live, String& page) const;

    String baseUrl_;
    String token_;
    String accessId_;
    String accessSecret_;
    String accountId_;
    String vendor_;       // claude_code / codex / antigravity
    String kind_;         // usage / credits
    String plan_;

    Snapshot snap_;
    bool     lastOk_    = false;  // last attempt brought data the collector vouches for
    int      failCount_ = 0;
    String   hint_;               // what to do about lastError()
    uint32_t savedHash_ = 0;      // of the snapshot already on flash
};
