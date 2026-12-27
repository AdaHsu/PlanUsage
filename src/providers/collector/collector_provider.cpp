#include "collector_provider.h"
#include "../../hal/board.h"
#include "../../net/http.h"
#include "../../util/timefmt.h"
#include <LittleFS.h>

namespace {

const char* ACCOUNTS_PATH = "/plan-usage/accounts";
const char* PROJECT_URL   = "https://github.com/AdaHsu/turmo-token-screen";

// Minutes to wait after the 1st, 2nd, 3rd... consecutive failure.
const int BACKOFF_MIN[] = { 1, 2, 5, 10 };
const int BACKOFF_STEPS = sizeof(BACKOFF_MIN) / sizeof(BACKOFF_MIN[0]);

// Same threshold the collector uses for its own `stale` flag.
const long STALE_AFTER_SEC = 15 * 60;

const size_t MAX_WINDOWS = 16;
const size_t MAX_EXTRAS  = 8;

const long PAGE_SEC = 5;

const uint16_t COLOR_ANTIGRAVITY = Ui::rgb565(66, 133, 244);

const char* vendorName(const String& vendor) {
    if (vendor == "claude_code") return "Claude";
    if (vendor == "codex")       return "Codex";
    if (vendor == "antigravity") return "Antigravity";
    return "Collector";
}

String badgeFor(const String& kind, const String& plan) {
    if (kind == "credits") return "CREDITS";
    String p = plan;
    p.trim();
    p.toUpperCase();
    return p;
}

// The panel fonts are ASCII only and draw nothing for other characters, so
// text from the collector that the panel cannot show is swapped for one it can.
String printable(const String& s, const String& fallback) {
    for (size_t i = 0; i < s.length(); i++) {
        if ((uint8_t)s[i] >= 0x80) return fallback;
    }
    return s.isEmpty() ? fallback : s;
}

String urlEncode(const String& s) {
    String out;
    out.reserve(s.length() + 8);
    for (size_t i = 0; i < s.length(); i++) {
        uint8_t c = (uint8_t)s[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else {
            char buf[4];
            snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

uint32_t fnv1a(const String& s) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < s.length(); i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

// Empty when there is nothing sensible to show, which includes a clock that
// has not synced yet and would put every reset decades away.
String resetText(time_t resetsAt, time_t now) {
    const long farthest = 60L * 86400;
    if (resetsAt <= 0 || resetsAt - now > farthest) return String();
    return TimeFmt::countdown(resetsAt, now);
}

// Turns a non-2xx status into something the user can act on. Returns true
// for a setup mistake, which retrying quickly will not fix.
bool explainStatus(int status, String& error, String& hint) {
    if (status == 401) {
        error = "Relay token rejected";
        hint  = "check it in settings";
        return true;
    }
    if (status == 403 || status == 302) {
        error = "Blocked by Access";
        hint  = "check the service token";
        return true;
    }
    if (status == 404) {
        error = "Account not found";
        hint  = "Discover again";
        return true;
    }
    if (status <= 0) error = "Collector unreachable";
    else             error = "Collector error (HTTP " + String(status) + ")";
    hint = "";
    return false;
}

}  // namespace

// --- identity ---------------------------------------------------------------

const char* CollectorProvider::typeName() const { return vendorName(vendor_); }

uint16_t CollectorProvider::accent() const {
    if (vendor_ == "claude_code") return Ui::COLOR_CLAUDE;
    if (vendor_ == "codex")       return Ui::COLOR_OPENAI;
    if (vendor_ == "antigravity") return COLOR_ANTIGRAVITY;
    return Ui::COLOR_ACCENT;
}

String CollectorProvider::subLabel() const { return badgeFor(kind_, plan_); }

String CollectorProvider::credentialId() const {
    if (baseUrl_.isEmpty() || token_.isEmpty()) return String();
    return baseUrl_ + "#" + String(fnv1a(token_), HEX);
}

String CollectorProvider::credentialHint() const {
    if (token_.isEmpty()) return String();
    return "via " + baseUrl_ + " " + maskCredential(token_);
}

String CollectorProvider::credentialSecret() const {
    JsonDocument doc;
    doc["url"]          = baseUrl_;
    doc["token"]        = token_;
    doc["accessId"]     = accessId_;
    doc["accessSecret"] = accessSecret_;
    String out;
    serializeJson(doc, out);
    return out;
}

void CollectorProvider::setCredential(const String& cred) {
    JsonDocument doc;
    if (deserializeJson(doc, cred)) return;
    baseUrl_      = doc["url"]          | "";
    token_        = doc["token"]        | "";
    accessId_     = doc["accessId"]     | "";
    accessSecret_ = doc["accessSecret"] | "";
    markDirty();
}

// --- settings ---------------------------------------------------------------

void CollectorProvider::loadSettings(const String& json) {
    JsonDocument doc;
    if (deserializeJson(doc, json)) return;
    baseUrl_      = doc["url"]          | "";
    token_        = doc["token"]        | "";
    accessId_     = doc["accessId"]     | "";
    accessSecret_ = doc["accessSecret"] | "";
    accountId_    = doc["accountId"]    | "";
    vendor_       = doc["vendor"]       | "";
    kind_         = doc["kind"]         | "";
    plan_         = doc["plan"]         | "";
    loadSnapshot();
}

String CollectorProvider::saveSettings() const {
    JsonDocument doc;
    doc["url"]          = baseUrl_;
    doc["token"]        = token_;
    doc["accessId"]     = accessId_;
    doc["accessSecret"] = accessSecret_;
    doc["accountId"]    = accountId_;
    doc["vendor"]       = vendor_;
    doc["kind"]         = kind_;
    doc["plan"]         = plan_;
    String out;
    serializeJson(doc, out);
    return out;
}

void CollectorProvider::resetData() {
    snap_      = Snapshot{};
    lastOk_    = false;
    failCount_ = 0;
    savedHash_ = 0;
}

String CollectorProvider::formHtml() const {
    String h;
    h.reserve(2560);

    h += "<p class=hint>Needs a running <a href=\"" + String(PROJECT_URL) +
         "\" target=_blank rel=noopener>TURMO collector</a>, v0.7.48 or newer.</p>";

    h += "<label>Collector URL";
    h += "<input name=p_url value=\"" + htmlEscape(baseUrl_) + "\" "
         "placeholder=\"http://192.168.1.10:8765\"></label>";
    h += "<p class=hint>On the LAN: <code>http://host:8765</code>. Through a Cloudflare "
         "Tunnel: <code>https://host/agents</code>. This account only updates while the "
         "machine running the TURMO collector is on.</p>";

    h += "<label>Relay token";
    h += "<input type=password name=p_token autocomplete=off placeholder=\"";
    h += token_.isEmpty() ? String("not set") : htmlEscape(maskCredential(token_));
    h += "\"></label>";
    h += "<p class=hint>Leave blank to keep the stored one. Over plain http it crosses "
         "your network unencrypted.</p>";

    h += "<label>Cloudflare Access client id (optional)";
    h += "<input type=password name=p_accessId autocomplete=off placeholder=\"";
    h += accessId_.isEmpty() ? String("not set") : htmlEscape(maskCredential(accessId_));
    h += "\"></label>";
    h += "<label>Cloudflare Access client secret (optional)";
    h += "<input type=password name=p_accessSecret autocomplete=off placeholder=\"";
    h += accessSecret_.isEmpty() ? String("not set") : htmlEscape(maskCredential(accessSecret_));
    h += "\"></label>";
    if (!accessId_.isEmpty() || !accessSecret_.isEmpty()) {
        h += "<label class=check><input type=checkbox name=p_accessClear value=1> "
             "Remove the stored Access id and secret</label>";
    }

    h += "<label>Account id";
    h += "<input name=p_accountId value=\"" + htmlEscape(accountId_) + "\" "
         "placeholder=\"filled in by Discover\"></label>";
    h += "<p class=hint>Press Discover to pick accounts from the collector. The device "
         "screen can only draw ASCII, so give each one an English name.</p>";
    return h;
}

bool CollectorProvider::applyForm(const FormSource& form, String& err) {
    String url = form.get("p_url");
    url.trim();
    // Accept a pasted endpoint as well as the bare base URL.
    int tail = url.indexOf(ACCOUNTS_PATH);
    if (tail >= 0) url = url.substring(0, tail);
    while (url.endsWith("/")) url.remove(url.length() - 1);
    // Blank keeps what is stored, which is also how "reuse the credential
    // from" carries the address over to a new row.
    if (!url.isEmpty()) baseUrl_ = url;

    String token = form.get("p_token");
    token.trim();
    if (!token.isEmpty()) token_ = token;

    if (form.has("p_accessClear")) {
        accessId_     = "";
        accessSecret_ = "";
    }
    String id = form.get("p_accessId");
    id.trim();
    if (!id.isEmpty()) accessId_ = id;
    String secret = form.get("p_accessSecret");
    secret.trim();
    if (!secret.isEmpty()) accessSecret_ = secret;

    String account = form.get("p_accountId");
    account.trim();
    if (account != accountId_) {
        accountId_ = account;
        vendor_    = "";
        kind_      = "";
        plan_      = "";
        resetData();   // another account's numbers are meaningless now
    }

    if (!baseUrl_.startsWith("http://") && !baseUrl_.startsWith("https://")) {
        err = "The collector URL has to start with http:// or https://.";
        return false;
    }
    if (token_.isEmpty()) {
        err = "A relay token is required.";
        return false;
    }
    if (accessId_.isEmpty() != accessSecret_.isEmpty()) {
        err = "Cloudflare Access needs both the client id and the secret.";
        return false;
    }
    setNeedsAuth(false);
    setError("");
    return true;
}

// --- network ----------------------------------------------------------------

String CollectorProvider::request(const String& path, int& status) const {
    Http::Header headers[4];
    size_t n = 0;
    headers[n++] = { "X-Relay-Token", token_ };
    headers[n++] = { "Accept",        "application/json" };
    if (!accessId_.isEmpty()) {
        headers[n++] = { "CF-Access-Client-Id",     accessId_ };
        headers[n++] = { "CF-Access-Client-Secret", accessSecret_ };
    }
    // Cloudflare is known to answer library default user agents with a 403.
    String agent = String("PlanUsage/") + Board::VERSION;
    Http::Response res = Http::get(baseUrl_ + path, headers, n, 10000, agent.c_str());
    status = res.status;
    return res.body;
}

bool CollectorProvider::discover(std::vector<Workspace>& out, String& err) {
    out.clear();

    int status = 0;
    String body = request(ACCOUNTS_PATH, status);
    if (status == 404) {
        err = "No PlanUsage API at that URL. Check the address, or update the collector.";
        return false;
    }
    if (status < 200 || status >= 300) {
        String hint;
        explainStatus(status, err, hint);
        if (!hint.isEmpty()) err += " - " + hint;
        err += ".";
        return false;
    }

    JsonDocument doc;
    if (deserializeJson(doc, body) || !doc["accounts"].is<JsonArrayConst>()) {
        err = "That URL did not answer like a collector.";
        return false;
    }

    for (JsonVariantConst a : doc["accounts"].as<JsonArrayConst>()) {
        String id = a["id"] | "";
        if (id.isEmpty()) continue;
        String vendor = a["provider"] | "";
        String kind   = a["kind"]     | "";
        String plan   = a["plan"]     | "";

        Workspace w;
        w.id   = id;
        w.name = a["label"] | "";
        if (w.name.isEmpty()) w.name = vendorName(vendor);
        w.kind = vendorName(vendor);
        String badge = badgeFor(kind, plan);
        if (!badge.isEmpty()) w.kind += " " + badge;

        JsonDocument meta;
        meta["vendor"] = vendor;
        meta["kind"]   = kind;
        meta["plan"]   = plan;
        serializeJson(meta, w.meta);
        out.push_back(w);
    }

    if (out.empty()) {
        err = "The collector has no accounts yet.";
        return false;
    }
    return true;
}

void CollectorProvider::selectWorkspace(const Workspace& w) {
    accountId_ = w.id;
    JsonDocument meta;
    deserializeJson(meta, w.meta);
    vendor_ = meta["vendor"] | "";
    kind_   = meta["kind"]   | "";
    plan_   = meta["plan"]   | "";
    resetData();
}

uint32_t CollectorProvider::refreshIntervalMs() const {
    if (failCount_ == 0) return 0;
    int step = failCount_ > BACKOFF_STEPS ? BACKOFF_STEPS : failCount_;
    return (uint32_t)BACKOFF_MIN[step - 1] * 60UL * 1000UL;
}

// Everything that ends without new data comes through here, so the old
// numbers stay, turn grey, and the retry interval grows.
FetchResult CollectorProvider::fail(FetchResult r, const String& error,
                                    const String& hint, bool retrySoon) {
    lastOk_ = false;
    hint_   = hint;
    setError(error);
    setNeedsAuth(r == FetchResult::Unauthorized);
    if (!retrySoon)                       failCount_ = BACKOFF_STEPS;
    else if (failCount_ < BACKOFF_STEPS)  failCount_++;
    return r;
}

FetchResult CollectorProvider::refresh(time_t now) {
    // First, whatever happens next: this is what the fetch gate keys off.
    markFetched(now);

    if (baseUrl_.isEmpty() || token_.isEmpty()) {
        return fail(FetchResult::NotConfigured, "No collector configured", "", false);
    }
    if (accountId_.isEmpty()) {
        return fail(FetchResult::NotConfigured, "No account picked",
                    "Discover in settings", false);
    }

    int status = 0;
    String body = request(String(ACCOUNTS_PATH) + "/" + urlEncode(accountId_), status);
    if (status < 200 || status >= 300) {
        String error, hint;
        bool setup = explainStatus(status, error, hint);
        FetchResult r = (setup && status != 404) ? FetchResult::Unauthorized
                                                 : FetchResult::Network;
        return fail(r, error, hint, !setup);
    }

    JsonDocument doc;
    if (deserializeJson(doc, body)) {
        return fail(FetchResult::Parse, "Bad collector response", "", true);
    }
    JsonVariantConst account = doc["account"];
    if (accountId_ != (account["id"] | "")) {
        return fail(FetchResult::Parse, "Bad collector response", "", true);
    }

    String vendor = account["provider"] | "";
    String kind   = account["kind"]     | "";
    String plan   = account["plan"]     | "";
    if (vendor != vendor_ || kind != kind_ || plan != plan_) {
        vendor_ = vendor;
        kind_   = kind;
        plan_   = plan;
        markDirty();
    }

    Snapshot fresh;
    parseAccount(account, fresh);
    // Right after a restart the collector knows the account but has no
    // numbers for it. Whatever is already here beats an empty screen.
    if (fresh.hasNumbers()) {
        snap_ = fresh;
        saveSnapshot(account);
    }

    // A 200 is not proof of new data: the collector also answers with old
    // numbers plus the reason it could not renew them.
    String remoteError = account["error"] | "";
    if (!remoteError.isEmpty()) {
        // The collector's own messages are in Chinese, which the panel cannot
        // draw. No fetch time means it has not received this account yet.
        const char* fallback = fresh.fetchedAt == 0 ? "No collector data yet"
                                                    : "Collector could not update";
        return fail(FetchResult::Ok, printable(remoteError, fallback), "", true);
    }
    if (!fresh.hasNumbers()) {
        return fail(FetchResult::Parse, "No quota data yet", "", true);
    }
    if ((account["stale"] | false) || fresh.fetchedAt == 0) {
        return fail(FetchResult::Ok, "Collector data is old", "", true);
    }

    lastOk_    = true;
    failCount_ = 0;
    hint_      = "";
    setNeedsAuth(false);
    setError("");
    return FetchResult::Ok;
}

// --- parsing ----------------------------------------------------------------

bool CollectorProvider::parseWindow(JsonVariantConst v, const char* nameKey, Window& out) {
    if (!v.is<JsonObjectConst>()) return false;
    out.group = v["group"] | "";
    out.label = v[nameKey] | "";

    JsonVariantConst used = v["used_pct"];
    JsonVariantConst left = v["remaining_pct"];
    out.known = used.is<double>() || left.is<double>();
    if (out.known) {
        out.used      = used.is<double>() ? used.as<double>() : 100.0 - left.as<double>();
        out.remaining = left.is<double>() ? left.as<double>() : 100.0 - used.as<double>();
    }

    out.seconds = v["window_seconds"] | 0L;
    if (out.seconds <= 0 && out.label == "5h")     out.seconds = 18000;
    if (out.seconds <= 0 && out.label == "weekly") out.seconds = 604800;
    out.resetsAt = TimeFmt::parseIso8601Utc(v["resets_at"] | "");
    return true;
}

// Every pool shows a 5h and a weekly line. One the collector left out gets an
// unknown placeholder, never the other window's number.
void CollectorProvider::completePairs(std::vector<Window>& windows) {
    std::vector<String> groups;
    for (const Window& w : windows) {
        bool seen = false;
        for (const String& g : groups) seen = seen || g == w.group;
        if (!seen) groups.push_back(w.group);
    }

    std::vector<Window> out;
    for (const String& group : groups) {
        for (const char* label : { "5h", "weekly" }) {
            Window pick;
            pick.group = group;
            pick.label = label;
            for (const Window& w : windows) {
                if (w.group == group && w.label == label) { pick = w; break; }
            }
            out.push_back(pick);
        }
        for (const Window& w : windows) {
            if (w.group == group && w.label != "5h" && w.label != "weekly") out.push_back(w);
        }
    }
    windows = out;
}

void CollectorProvider::parseAccount(JsonVariantConst a, Snapshot& out) {
    for (JsonVariantConst v : a["windows"].as<JsonArrayConst>()) {
        Window w;
        if (out.windows.size() < MAX_WINDOWS && parseWindow(v, "label", w)) out.windows.push_back(w);
    }
    completePairs(out.windows);

    for (JsonVariantConst v : a["extras"].as<JsonArrayConst>()) {
        Window w;
        if (out.extras.size() < MAX_EXTRAS && parseWindow(v, "name", w)) out.extras.push_back(w);
    }

    JsonVariantConst c = a["credits"];
    if (c["amount_minor"].is<long>()) {
        out.hasCredits            = true;
        out.credits.amountMinor   = c["amount_minor"].as<long>();
        out.credits.exponent      = c["exponent"] | 2;
        out.credits.currency      = c["currency"] | "";
        out.credits.grantMinor    = c["last_grant_amount_minor"] | 0L;
        out.credits.lastGrantedAt = TimeFmt::parseIso8601Utc(c["last_granted_at"] | "");
        out.credits.hasGrant      = c["last_grant_amount_minor"].is<long>() &&
                                    out.credits.lastGrantedAt > 0;
    }

    out.resetCredits = a["reset_credits_available"] | -1;
    out.fetchedAt    = TimeFmt::parseIso8601Utc(a["fetched_at"] | "");
    out.host         = a["host"] | "";
}

// --- snapshot on flash ------------------------------------------------------

// Kept in its own small file rather than in the settings blob: it changes on
// every fetch, and that should not rewrite the file holding every account's
// credentials.
String CollectorProvider::snapshotPath() const {
    return "/collector-" + String(fnv1a(baseUrl_ + "\n" + accountId_), HEX) + ".json";
}

void CollectorProvider::loadSnapshot() {
    resetData();
    if (accountId_.isEmpty() || !LittleFS.exists(snapshotPath())) return;

    fs::File f = LittleFS.open(snapshotPath(), "r");
    if (!f) return;
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err || accountId_ != (doc["id"] | "")) return;
    parseAccount(doc.as<JsonVariantConst>(), snap_);
}

void CollectorProvider::saveSnapshot(JsonVariantConst account) {
    String text;
    serializeJson(account, text);
    uint32_t hash = fnv1a(text);
    if (hash == savedHash_) return;   // the collector served its cache again

    fs::File f = LittleFS.open(snapshotPath(), "w");
    if (!f) return;
    size_t written = f.print(text);
    f.close();
    if (written == text.length()) savedHash_ = hash;
}

// --- screen -----------------------------------------------------------------

// Live means the last attempt worked and the numbers are recent by the
// collector's own clock. Anything else is drawn grey.
bool CollectorProvider::isLive(time_t now) const {
    if (!lastOk_ || snap_.fetchedAt <= 0) return false;
    long age = (long)(now - snap_.fetchedAt);
    return age > -STALE_AFTER_SEC && age <= STALE_AFTER_SEC;
}

// Portrait is too narrow for an error beside the age, but has height to
// spare, so the error and its hint get lines of their own there.
int CollectorProvider::statusHeight(const RenderCtx& ctx) const {
    if (ctx.landscape || lastError().isEmpty()) return 13;
    return hint_.isEmpty() ? 25 : 36;
}

// Small print: what is wrong (or where this came from) on the left, how old
// the numbers are on the right.
void CollectorProvider::drawStatus(const RenderCtx& ctx, const String& page) const {
    TFT_eSPI& g = ctx.g;
    const int y = ctx.y + 2, left = ctx.x + 8, right = ctx.x + ctx.w - 8;

    // A clock that never synced sits decades before any real timestamp.
    bool ageKnown = snap_.fetchedAt > 0 && ctx.now > snap_.fetchedAt - STALE_AFTER_SEC;
    String age = ageKnown ? TimeFmt::age(snap_.fetchedAt, ctx.now) : String("time unknown");
    if (!page.isEmpty()) age = "p" + page + "  " + age;
    g.setTextDatum(TR_DATUM);
    g.setTextColor(Ui::COLOR_MUTED, Ui::COLOR_BG);
    g.drawString(age, right, y, 1);

    String note;
    uint16_t color = Ui::COLOR_MUTED;
    if (!lastError().isEmpty()) {
        note  = lastError();
        if (ctx.landscape && !hint_.isEmpty()) note += " - " + hint_;
        color = Ui::COLOR_DANGER;
    } else if (snap_.resetCredits >= 0) {
        note = String(snap_.resetCredits) + " resets";
    } else {
        note = printable(snap_.host, "");
    }

    g.setTextDatum(TL_DATUM);
    g.setTextColor(color, Ui::COLOR_BG);
    if (ctx.landscape || lastError().isEmpty()) {
        int room = right - left - g.textWidth(age, 1) - 8;
        g.drawString(Ui::fit(g, note, room, 1), left, y, 1);
        return;
    }
    g.drawString(Ui::fit(g, note, right - left, 1), left, y + 11, 1);
    g.drawString(Ui::fit(g, hint_, right - left, 1), left, y + 22, 1);
}

void CollectorProvider::drawBig(const RenderCtx& ctx, int y, int h,
                                const Window& w, bool live) const {
    TFT_eSPI& g = ctx.g;
    const int left = ctx.x + 8, right = ctx.x + ctx.w - 8;

    Ui::Pace pace;
    if (w.known) pace = Ui::pace(w.used, w.resetsAt, w.seconds, ctx.now);
    bool verdict = live && pace.color != Ui::COLOR_MUTED;

    String title = w.label == "5h"     ? String("5-hour")
                 : w.label == "weekly" ? String("Weekly")
                                       : printable(w.label, "Window");
    g.setTextDatum(TL_DATUM);
    g.setTextColor(Ui::COLOR_MUTED, Ui::COLOR_BG);
    g.drawString(Ui::fit(g, title + " left", right - left - 70, 2), left, y, 2);

    String value = w.known ? String((int)(w.remaining + 0.5)) + "%" : String("--");
    g.setTextDatum(TR_DATUM);
    g.setTextColor(!live || !w.known ? Ui::COLOR_MUTED : verdict ? pace.color : Ui::COLOR_TEXT,
                   Ui::COLOR_BG);
    g.drawString(value, right, y, 4);

    // Same proportions as Ui::windowRow. The bar holds what is left, so the
    // tick marks how much should be left at an even pace.
    const bool roomy = h >= 56;
    int barY = y + (roomy ? 24 : 19);
    int barH = h >= 60 ? 12 : 8;
    Ui::bar(g, left, barY, right - left, barH, w.known ? w.remaining : 0,
            !live ? Ui::COLOR_MUTED : verdict ? pace.color : Ui::COLOR_ACCENT,
            pace.elapsed > 0 ? (1.0 - pace.elapsed) * 100.0 : -1);

    int footY = barY + barH + (roomy ? 4 : 2);
    String reset = resetText(w.resetsAt, ctx.now);
    if (reset.isEmpty() || footY + 10 > y + h) return;
    reset = "resets " + reset;
    g.setTextColor(Ui::COLOR_MUTED, Ui::COLOR_BG);
    g.drawString(reset, right, footY, 2);
    if (live && g.textWidth(pace.label, 2) + g.textWidth(reset, 2) + 8 <= right - left) {
        g.setTextDatum(TL_DATUM);
        g.drawString(pace.label, left, footY, 2);
    }
}

// Compact line. Landscape puts everything side by side; portrait is too
// narrow for that and moves the bar underneath.
void CollectorProvider::drawRow(const RenderCtx& ctx, int y, const Window& w,
                                int labelW, bool small, bool live) const {
    TFT_eSPI& g = ctx.g;
    const uint8_t font = small ? 1 : 2;
    const int left = ctx.x + 8, right = ctx.x + ctx.w - 8;
    const int smallY = small ? y : y + 4;

    Ui::Pace pace;
    if (w.known) pace = Ui::pace(w.used, w.resetsAt, w.seconds, ctx.now);
    bool verdict = live && pace.color != Ui::COLOR_MUTED;

    g.setTextDatum(TL_DATUM);
    g.setTextColor(Ui::COLOR_MUTED, Ui::COLOR_BG);
    g.drawString(Ui::fit(g, printable(w.label, "Limit"), labelW, font), left, y, font);

    g.setTextDatum(TR_DATUM);
    g.drawString(resetText(w.resetsAt, ctx.now), right, smallY, 1);

    const int pctRight = right - 46;
    String value = w.known ? String((int)(w.remaining + 0.5)) + "%" : String("--");
    g.setTextColor(!live || !w.known ? Ui::COLOR_MUTED : verdict ? pace.color : Ui::COLOR_TEXT,
                   Ui::COLOR_BG);
    g.drawString(value, pctRight, y, font);

    uint16_t barColor = !live ? Ui::COLOR_MUTED : verdict ? pace.color : Ui::COLOR_ACCENT;
    double   marker   = pace.elapsed > 0 ? (1.0 - pace.elapsed) * 100.0 : -1;
    double   amount   = w.known ? w.remaining : 0;
    if (ctx.landscape) {
        int barX = left + labelW + 8;
        Ui::bar(g, barX, small ? y : y + 5, pctRight - 40 - barX, 7, amount, barColor, marker);
    } else {
        Ui::bar(g, left, y + (small ? 11 : 18), right - left, 6, amount, barColor, marker);
    }
}

// One titled block per quota pool, plus one for the per-model extras. Blocks
// that do not fit on one screen take turns.
void CollectorProvider::drawSections(const RenderCtx& ctx, int top, bool live,
                                     String& page) const {
    TFT_eSPI& g = ctx.g;
    const int headH = 17, gapH = 4;
    const int rowH  = ctx.landscape ? 20 : 30;
    const int avail = ctx.y + ctx.h - top;
    const size_t maxRows = max(1, (avail - headH) / rowH);

    std::vector<Section> sections;
    int unnamed = 0;
    auto add = [&](const Window& w, const String& title, bool startNew) {
        if (startNew || sections.back().rows.size() >= maxRows) {
            sections.push_back(Section{ title, {} });
        }
        sections.back().rows.push_back(&w);
    };
    String title;
    for (size_t i = 0; i < snap_.windows.size(); i++) {
        const Window& w = snap_.windows[i];
        bool startNew = i == 0 || w.group != snap_.windows[i - 1].group;
        if (startNew) {
            title = printable(w.group, "");
            if (title.isEmpty()) title = "Quota " + String(++unnamed);
        }
        add(w, title, startNew);
    }
    for (size_t i = 0; i < snap_.extras.size(); i++) {
        add(snap_.extras[i], "Per model", i == 0);
    }

    // Greedy fill: pageOf[i] is the page section i lands on.
    std::vector<int> pageOf;
    int pages = 1, used = 0;
    for (const Section& s : sections) {
        int h = headH + (int)s.rows.size() * rowH;
        if (used > 0 && used + h > avail) { pages++; used = 0; }
        used += h + gapH;
        pageOf.push_back(pages - 1);
    }
    int current = pages > 1 ? (int)((ctx.now / PAGE_SEC) % pages) : 0;
    if (pages > 1) page = String(current + 1) + "/" + String(pages);

    int y = top;
    for (size_t i = 0; i < sections.size(); i++) {
        if (pageOf[i] != current) continue;
        const Section& s = sections[i];

        g.setTextDatum(TR_DATUM);
        g.setTextColor(Ui::COLOR_MUTED, Ui::COLOR_BG);
        g.drawString("left", ctx.x + ctx.w - 54, y + 4, 1);
        g.drawString("resets", ctx.x + ctx.w - 8, y + 4, 1);
        g.setTextDatum(TL_DATUM);
        g.setTextColor(live ? Ui::COLOR_TEXT : Ui::COLOR_MUTED, Ui::COLOR_BG);
        g.drawString(Ui::fit(g, s.title, ctx.w - 92, 2), ctx.x + 8, y, 2);
        y += headH;

        int labelW = 0;
        for (const Window* w : s.rows) {
            labelW = max(labelW, (int)g.textWidth(printable(w->label, "Limit"), 2));
        }
        labelW = min(labelW, ctx.landscape ? 110 : 70);
        for (const Window* w : s.rows) {
            drawRow(ctx, y, *w, labelW, false, live);
            y += rowH;
        }
        y += gapH;
    }
}

void CollectorProvider::show(const RenderCtx& ctx) {
    TFT_eSPI& g = ctx.g;

    if (!hasData()) {
        String msg = lastError().isEmpty() ? String("No data yet") : lastError();
        Ui::centeredMessage(g, ctx.x, ctx.y, ctx.w, ctx.h - 20, msg,
                            lastError().isEmpty() ? Ui::COLOR_MUTED : Ui::COLOR_DANGER);
        if (!hint_.isEmpty()) {
            Ui::centeredMessage(g, ctx.x, ctx.y + 20, ctx.w, ctx.h - 20, hint_);
        }
        return;
    }

    const bool live = isLive(ctx.now);

    if (snap_.hasCredits) {
        int top = statusHeight(ctx);
        drawStatus(ctx, "");
        Ui::balancePanel(g, ctx.x, ctx.y + top, ctx.w, ctx.h - top, snap_.credits, !live);
        return;
    }

    // The usual account: one pool, two windows, a few extras. Anything richer
    // (Antigravity has a pair per pool) gets the compact sections.
    if (snap_.windows.size() == 2 && snap_.windows[0].group.isEmpty() &&
        snap_.extras.size() <= 3) {
        int statusH = statusHeight(ctx);
        drawStatus(ctx, "");
        const int extraH = ctx.landscape ? 14 : 24;
        int extrasH = snap_.extras.empty() ? 0 : (int)snap_.extras.size() * extraH + 6;
        int rowH    = (ctx.h - statusH - extrasH) / 2;
        if (rowH > 90) rowH = 90;

        int y = ctx.y + statusH;
        for (const Window& w : snap_.windows) {
            drawBig(ctx, y, rowH - 2, w, live);
            y += rowH;
        }
        if (!snap_.extras.empty()) {
            g.drawFastHLine(ctx.x + 8, y, ctx.w - 16, Ui::COLOR_DIVIDER);
            y += 5;
        }
        for (const Window& w : snap_.extras) {
            drawRow(ctx, y, w, ctx.landscape ? 100 : 80, true, live);
            y += extraH;
        }
        return;
    }

    // Laid out before the status line, which shows the page number.
    String page;
    drawSections(ctx, ctx.y + statusHeight(ctx), live, page);
    drawStatus(ctx, page);
}
