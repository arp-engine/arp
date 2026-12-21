#include "core/io/browser_save_slot.h"

#include <algorithm>
#include <emscripten.h>
#include <limits>
#include <string_view>

namespace arp::core::io {
namespace {
// The JS operation owns snapshots, never a borrowed Wasm view. The address is
// only an opaque key. An abandoned callback cannot complete a reused address.
EM_JS(void, beginSlot, (const void* id, const char* name, const char* data, int size, int limit), {
    // clang-format off
    const slots = Module.arpSaveSlots ||= new Map();
    const baseline = slots.get(id)?.bytes;
    const slot = { status: "pending" };
    slots.set(id, slot);
    try {
        const key = UTF8ToString(name);
        const writing = data !== 0;
        const replacement = writing ? new Uint8Array(HEAPU8.subarray(data, data + size)) : null;
        const request = indexedDB.open("arp.saves", 1);
        request.onupgradeneeded = () => request.result.createObjectStore("records");
        request.onblocked = () => { slot.status = "ARP-SAVE-IDB-BLOCKED"; };
        request.onerror = () => { slot.status = "ARP-SAVE-IDB-OPEN"; };
        request.onsuccess = () => {
            const db = request.result;
            try {
                if (slots.get(id) !== slot || slot.status !== "pending") return;
                const tx = db.transaction("records", writing ? "readwrite" : "readonly");
                const records = tx.objectStore("records");
                const cursor = records.openCursor(IDBKeyRange.only(key));
                let outcome = "ARP-SAVE-IDB-TRANSACTION";
                tx.onabort = () => { slot.status = "ARP-SAVE-IDB-ABORT"; };
                tx.oncomplete = () => { slot.status = outcome; };
                cursor.onsuccess = () => {
                    if (slots.get(id) !== slot) return;
                    const entry = cursor.result;
                    const current = entry ? entry.value : null;
                    if (entry && !(current instanceof Uint8Array)) {
                        outcome = "ARP-SAVE-IDB-FORMAT";
                    } else if (entry && current.byteLength > limit) {
                        outcome = "ARP-SAVE-CONTENT-BUDGET";
                    } else if (!writing) {
                        slot.bytes = current;
                        outcome = entry ? "loaded" : "missing";
                    } else if (baseline === null ? !entry :
                        entry && baseline && current.length === baseline.length &&
                        baseline.every((byte, i) => byte === current[i])) {
                        records.put(replacement, key);
                        slot.bytes = replacement;
                        outcome = "committed";
                    } else {
                        outcome = "ARP-FILE-PRECONDITION-CHANGED";
                    }
                };
            } catch {
                slot.status = "ARP-SAVE-IDB-TRANSACTION";
            } finally {
                db.close();
            }
        };
    } catch {
        slot.status = "ARP-SAVE-IDB-UNAVAILABLE";
    }
    // clang-format on
});

EM_JS(int, pollSlot, (const void* id, char* status, int capacity), {
    // clang-format off
    const slot = Module.arpSaveSlots.get(id);
    if (slot.status === "pending") return -1;
    stringToUTF8(slot.status, status, capacity);
    return slot.status === "loaded" ? slot.bytes.length : 0;
    // clang-format on
});

EM_JS(void, copySlot, (const void* id, unsigned char* output), {
    // clang-format off
    HEAPU8.set(Module.arpSaveSlots.get(id).bytes, output);
    // clang-format on
});

EM_JS(void, releaseSlot, (const void* id), {
    // clang-format off
    Module.arpSaveSlots?.delete(id);
    // clang-format on
});
} // namespace

BrowserSaveSlot::BrowserSaveSlot(pmr::String key, std::size_t maxBytes, Validate validate)
    : key_(std::move(key)), maxBytes_(maxBytes), validate_(validate)
{}

BrowserSaveSlot::~BrowserSaveSlot()
{
    releaseSlot(this);
}

bool BrowserSaveSlot::load()
{
    return begin(nullptr);
}

bool BrowserSaveSlot::save(const pmr::String& content)
{
    return begin(&content);
}

bool BrowserSaveSlot::begin(const pmr::String* content)
{
    diagnostic_.clear();
    if (pending_)
        diagnostic_ = "ARP-SAVE-IDB-BUSY";
    else if (!validate_ || !maxBytes_ || maxBytes_ > std::numeric_limits<int>::max() || key_.empty()
        || !std::all_of(key_.begin(), key_.end(), [](unsigned char c) {
               return c >= 0x21 && c <= 0x7e;
           }))
        diagnostic_ = "ARP-SAVE-IDB-CONTRACT";
    else if (content && !writable_)
        diagnostic_ = "ARP-SAVE-IDB-LOAD-REQUIRED";
    else if (content && content->size() > maxBytes_)
        diagnostic_ = "ARP-SAVE-CONTENT-BUDGET";
    if (!diagnostic_.empty())
        return false;
    if (content && !validate_({content->begin(), content->end()}, maxBytes_, diagnostic_))
        return false;
    writable_ = false;
    pending_ = true;
    beginSlot(this,
        key_.c_str(),
        content ? content->c_str() : nullptr,
        content ? static_cast<int>(content->size()) : 0,
        static_cast<int>(maxBytes_));
    return true;
}

bool BrowserSaveSlot::take(AtomicFileResult& result)
{
    if (!pending_)
        return false;
    char status[64]{};
    const int length = pollSlot(this, status, sizeof(status));
    if (length < 0)
        return false;
    pending_ = false;
    result = {};
    const std::string_view state(status);
    if (state == "loaded") {
        result.bytes.resize(static_cast<std::size_t>(length));
        if (length)
            copySlot(this, result.bytes.data());
        result.success = validate_(result.bytes, maxBytes_, result.diagnostic);
    } else if (state == "committed") {
        result.success = result.committed = true;
    } else if (state == "missing") {
        result.missing = true;
        result.diagnostic = "ARP-FILE-MISSING";
    } else
        result.diagnostic = status;
    writable_ = result.success || result.missing;
    return true;
}
} // namespace arp::core::io
