#include "MidiEngine.h"
#include "../Data/OberheimDefs.h"
#include "../Data/XpanderData.h"
#include "BinaryData.h"

MidiEngine::MidiEngine(std::unique_ptr<IMidiBackend> backend)
    : midiOutputBackend_(std::move(backend))
{
    // Reproduce the pre-Phase-4 drain body exactly: send the SysEx, then inspect its bytes
    // to update the cross-thread atomics that stay on MidiEngine (not in MidiSendQueue).
    // `now` is the drain's shared snapshot, passed through so lastModSentTime_ tracks the
    // same clock the drain used (see MidiSendQueue::drain).
    sendScheduler_.onSendSysex = [this](const std::vector<uint8_t>& bytes, juce::uint32 now)
    {
        sendSysex(bytes);
        // Page-select format: F0 10 id 0B page mode F7 (7 bytes, cmd at [3]).
        // Only real parameter pages (>= PAGE_VCO1) become the hardware-knob
        // fallback page; Master/MIDI/Tune command pages (< 0x20) must not clobber
        // lastSentPage: the synth sends knob-delta messages with no preceding
        // page-select unless the front panel changed pages, so we fall back to
        // this value to know which page an unattributed knob delta belongs to.
        if (bytes.size() == 7 && bytes[3] == 0x0B
            && bytes[4] >= Matrix12::PAGE_VCO1)
        {
            lastSentPage = bytes[4];
            lastSentMode = bytes[5];
            // Also refresh currentRxPage/SubPage (normally receive-only, updated in
            // handlePageSelect when the synth itself reports a page change) -- a page-select
            // we just successfully sent moves the hardware there too, and enqueuePageSelectIfNeeded
            // compares against currentRxPage to detect external divergence. Without this, once
            // that divergence check ever fires once, it would keep firing forever afterward
            // (currentRxPage would stay frozen at the last hardware-reported page and never
            // reflect that our own correcting page-select actually landed).
            currentRxPage    = bytes[4];
            currentRxSubPage = bytes[5];
        }
        // Mod routing format: F0 10 id 0F ... (cmd at [3]).
        // Record send time so handleModRouting can suppress the hardware echo.
        if (bytes.size() >= 4 && bytes[3] == 0x0F)
            lastModSentTime_ = now;
    };

    for (auto& pending : pendingHostCc_)
        pending.store(-1, std::memory_order_relaxed);

    deviceManager.addChangeListener(this);
    startTimer(5);  // drain send queue at ~5 ms resolution
}

MidiEngine::~MidiEngine()
{
    modulationBridge_.stop();
    stopTimer();
    sendScheduler_.reset();
    masterReference.clear();
    auto& dm = activeManager();
    dm.removeChangeListener(this);
    for (auto& d : juce::MidiInput::getAvailableDevices()) {
        if (dm.isMidiInputDeviceEnabled(d.identifier)) {
            dm.removeMidiInputDeviceCallback(d.identifier, this);
            dm.setMidiInputDeviceEnabled(d.identifier, false);
        }
    }
    const juce::ScopedLock sl(listenerLock);
    listeners.clear();
}

juce::AudioDeviceManager& MidiEngine::activeManager()
{
    return externalDeviceManager ? *externalDeviceManager : deviceManager;
}

juce::AudioDeviceManager& MidiEngine::getDeviceManager()
{
    return activeManager();
}

void MidiEngine::useDeviceManager(juce::AudioDeviceManager& dm)
{
    // Detach from internal manager: remove listener and disable any enabled inputs
    auto& current = activeManager();
    current.removeChangeListener(this);
    for (auto& d : juce::MidiInput::getAvailableDevices()) {
        if (current.isMidiInputDeviceEnabled(d.identifier)) {
            current.removeMidiInputDeviceCallback(d.identifier, this);
            current.setMidiInputDeviceEnabled(d.identifier, false);
        }
    }

    externalDeviceManager = &dm;
    dm.addChangeListener(this);
    syncMidiInputCallbacks();
    syncMidiOutputFromDeviceManager();
}

void MidiEngine::changeListenerCallback(juce::ChangeBroadcaster*)
{
    syncMidiInputCallbacks();
    syncMidiOutputFromDeviceManager();
}

void MidiEngine::syncMidiInputCallbacks()
{
    auto& dm = activeManager();
    for (auto& d : juce::MidiInput::getAvailableDevices()) {
        if (dm.isMidiInputDeviceEnabled(d.identifier))
            dm.addMidiInputDeviceCallback(d.identifier, this);
    }
}

void MidiEngine::syncMidiOutputFromDeviceManager()
{
    if (externalDeviceManager == nullptr) return;

    auto id = externalDeviceManager->getDefaultMidiOutputIdentifier();
    juce::String deviceName;
    for (auto& d : juce::MidiOutput::getAvailableDevices())
        if (d.identifier == id) { deviceName = d.name; break; }

    if (deviceName != getCurrentMidiOutputName())
        setMidiOutput(deviceName);
}

void MidiEngine::setMidiInput(const juce::String& deviceName)
{
    // Disable all currently-enabled inputs, then enable just the named one.
    auto& dm = activeManager();
    for (auto& d : juce::MidiInput::getAvailableDevices()) {
        if (dm.isMidiInputDeviceEnabled(d.identifier)) {
            dm.removeMidiInputDeviceCallback(d.identifier, this);
            dm.setMidiInputDeviceEnabled(d.identifier, false);
        }
    }
    if (deviceName.isNotEmpty())
        addMidiInput(deviceName);
}

void MidiEngine::addMidiInput(const juce::String& deviceName)
{
    auto& dm = activeManager();
    for (auto& d : juce::MidiInput::getAvailableDevices()) {
        if (d.name == deviceName) {
            dm.setMidiInputDeviceEnabled(d.identifier, true);
            dm.addMidiInputDeviceCallback(d.identifier, this);
            juce::String msg = "Connected Input: " + d.name;
            const juce::ScopedLock sl(listenerLock);
            DBG(msg);
            for (auto* l : listeners) l->onStatusUpdate(msg);
            return;
        }
    }
}

void MidiEngine::removeMidiInput(const juce::String& deviceName)
{
    auto& dm = activeManager();
    for (auto& d : juce::MidiInput::getAvailableDevices()) {
        if (d.name == deviceName) {
            dm.removeMidiInputDeviceCallback(d.identifier, this);
            dm.setMidiInputDeviceEnabled(d.identifier, false);
            juce::String msg = "Disconnected Input: " + d.name;
            const juce::ScopedLock sl(listenerLock);
            DBG(msg);
            for (auto* l : listeners) l->onStatusUpdate(msg);
            return;
        }
    }
}

juce::StringArray MidiEngine::getEnabledMidiInputNames() const
{
    auto& dm = const_cast<MidiEngine*>(this)->activeManager();
    juce::StringArray names;
    for (auto& d : juce::MidiInput::getAvailableDevices()) {
        if (dm.isMidiInputDeviceEnabled(d.identifier))
            names.add(d.name);
    }
    return names;
}

void MidiEngine::setMidiOutput(const juce::String& deviceName) {
    const auto previousOutput = midiOutputBackend_->isOpen() ? midiOutputBackend_->getName() : juce::String();
    juce::String openedIdentifier;
    {
        // Lock: the MIDI thread dereferences midiOutputBackend_ in the thru-forward path.
        const juce::ScopedLock sl(listenerLock);
        midiOutputBackend_->close();
        if (midiOutputBackend_->open(deviceName))
            openedIdentifier = midiOutputBackend_->getIdentifier();
    }
    // Keep the shared device manager's default output in agreement, otherwise
    // its next change broadcast makes syncMidiOutputFromDeviceManager() revert
    // (or disconnect) this selection. No-op guard prevents broadcast loops.
    if (externalDeviceManager != nullptr
        && externalDeviceManager->getDefaultMidiOutputIdentifier() != openedIdentifier)
        externalDeviceManager->setDefaultMidiOutputDevice(openedIdentifier);
    sendScheduler_.reset();  // clears the queue + queued-page dedup state (leaves nextSendTime_)
    // Reopening the window sets the same port again; that doesn't change what's on the synth.
    if (deviceName != previousOutput) multiLive_ = false;
    multiEditing_  = multiEditQueued_ = false;
    multiPending_  = {};
    lastSentPage   = -1;     // unrelated cross-thread atomics — stay on MidiEngine
    lastSentMode   = -1;
    juce::String name = midiOutputBackend_->isOpen() ? midiOutputBackend_->getName() : juce::String();
    const juce::ScopedLock sl(listenerLock);
    for (auto* l : listeners) l->onMidiOutputChanged(name);
}

void MidiEngine::setSysexID(int id) { sysexID = id; }

void MidiEngine::setSynthInput(const juce::String& deviceName)
{
    const juce::ScopedLock sl(listenerLock);
    synthInputName = deviceName;
}

juce::String MidiEngine::getSynthInputName() const
{
    const juce::ScopedLock sl(listenerLock);
    return synthInputName;
}

bool MidiEngine::hasSeenSynthThisSession() const
{
    const juce::ScopedLock sl(listenerLock);
    return synthSeenThisSession;
}

void MidiEngine::broadcastParameterChange(int page, int paramCol, int value, bool isDelta, bool isButton) {
    const juce::ScopedLock sl(listenerLock);
    for (auto* l : listeners)
        l->onParameterChangedFromHardware(page, paramCol, value, isDelta, isButton);
}

juce::String MidiEngine::getCurrentMidiInputName() const
{
    auto names = getEnabledMidiInputNames();
    return names.isEmpty() ? juce::String() : names[0];
}

juce::String MidiEngine::getCurrentMidiOutputName() const {
    return midiOutputBackend_->isOpen() ? midiOutputBackend_->getName() : juce::String();
}

juce::StringArray MidiEngine::getMidiInputs() const {
    juce::StringArray names;
    for (auto& d : juce::MidiInput::getAvailableDevices()) names.add(d.name);
    return names;
}

juce::StringArray MidiEngine::getMidiOutputs() const {
    juce::StringArray names;
    for (auto& d : juce::MidiOutput::getAvailableDevices()) names.add(d.name);
    return names;
}

void MidiEngine::sendSysex(const std::vector<unsigned char>& data) {
    if (midiOutputBackend_->isOpen() && !data.empty()) {
        // createSysExMessage adds its own F0/F7 wrapper.
        // Strip them from the data if the caller already included them.
        const uint8_t* sysexData = data.data();
        int sysexSize = (int)data.size();
        if (sysexSize >= 2 && sysexData[0] == 0xF0 && sysexData[sysexSize - 1] == 0xF7) {
            ++sysexData;
            sysexSize -= 2;
        }
        midiOutputBackend_->send(juce::MidiMessage::createSysExMessage(sysexData, sysexSize));
        const juce::ScopedLock sl(listenerLock);
        for (auto* l : listeners) l->onMidiActivity(false);
    }
}

// ---------------------------------------------------------------------------
// Send-queue implementation
// ---------------------------------------------------------------------------

void MidiEngine::timerCallback()
{
    auto now = juce::Time::getMillisecondCounter();

    // Drain any CC values pushed from EITHER a real external MIDI input (a controller, or
    // a DAW's own plugin chain looped back via a virtual port -- handleIncomingMidiMessage,
    // MIDI thread) OR a DAW host's own plugin-chain MIDI buffer
    // (AudioProcessor::processBlock, audio thread) -- both defer through the same
    // pushHostControllerValue seam so applyCcMapping (which can send to hardware) only
    // ever runs here, on the message thread. Only the latest push per CC number since the
    // last drain survives for the UI-update side; the hardware-send side has its own
    // separate throttle inside applyCcMapping (see pendingCcSend_ below).
    for (size_t cc = 0; cc < pendingHostCc_.size(); ++cc)
    {
        int val = pendingHostCc_[cc].exchange(-1, std::memory_order_relaxed);
        if (val >= 0)
            applyCcMapping((int)cc, val);
    }

    // Flush a coalesced mod-matrix amount drag once its throttle window has passed --
    // sends only the latest value a fast drag settled on, never an intermediate tick.
    if (pendingModAmount_.valid && !shouldCoalesceModAmount(now, lastModAmountSendTime_, Oberheim::kModCmdGapMs))
    {
        auto pending = pendingModAmount_;
        pendingModAmount_.valid = false;
        sendModAmountNow(pending.destIndex, pending.idSource, pending.amount);
    }

    // Same flush shape for CC-driven parameter sends throttled inside applyCcMapping --
    // a continuously-running CC source (e.g. a DAW MIDI FX LFO) settles on a final value
    // once it stops changing within the throttle window; that's what actually reaches
    // hardware, not every intermediate tick. The gate is shared across every mapped CC
    // (see lastCcSendTime_'s declaration), so at most ONE pending CC is flushed per tick
    // here, not one per CC -- ccFlushCursor_ round-robins across whichever are pending so
    // two or more concurrently-active CCs each still get their turn, just staggered,
    // instead of one starving the rest or all of them flushing at once.
    if (!shouldCoalesceModAmount(now, lastCcSendTime_, Oberheim::kCcSendThrottleMs))
    {
        for (int i = 0; i < (int)pendingCcSend_.size(); ++i)
        {
            int cc = (ccFlushCursor_ + i) % (int)pendingCcSend_.size();
            auto& pending = pendingCcSend_[(size_t)cc];
            if (pending.valid)
            {
                auto toSend = pending;
                pending.valid = false;
                lastCcSendTime_ = now;
                ccFlushCursor_  = (cc + 1) % (int)pendingCcSend_.size();
                sendParameterToSynth(toSend.page, toSend.paramCol, toSend.value, false);
                break;
            }
        }
    }

    updateVoiceState(now);
    updateMultiState(now);
    updateMultiEdit(now);

    // Drain the send queue; the byte-inspection side-effects (lastSentPage/Mode,
    // lastModSentTime_) run via sendScheduler_.onSendSysex, wired in the constructor.
    sendScheduler_.drain(now);
}

// Thin forwarders to sendScheduler_ — the ~12 internal call sites keep their signatures.
void MidiEngine::enqueueMessage(std::vector<uint8_t> bytes, int delayAfterMs)
{
    sendScheduler_.enqueueMessage(std::move(bytes), delayAfterMs);
}

void MidiEngine::enqueueAction(std::function<void()> action, int delayAfterMs)
{
    sendScheduler_.enqueueAction(std::move(action), delayAfterMs);
}

void MidiEngine::enqueuePageSelectIfNeeded(int page, int mode, int settleMs, bool force)
{
    // If the hardware itself has told us (via a genuinely received page-select -- e.g. the
    // user pressed a front-panel page button) that its live page differs from the one we're
    // about to target, our own dedup state (lastQueuedPage_, purely OUR outgoing history) is
    // stale: force the page-select even if it matches what we last sent, or the next bare
    // parameter byte lands on whatever page the hardware is actually showing instead. Found
    // 2026-09-22: a CC continuously mapped to VCF Freq kept correctly modulating VCF Freq
    // until the user manually switched the Xpander's front panel to a different page, at
    // which point the same CC silently started modulating whatever parameter shares
    // VCF_FREQ's paramCol on that other page instead.
    if (!force)
    {
        int rxPage = currentRxPage.load();
        if (rxPage >= 0 && rxPage != page) force = true;
    }
    // sysexID lives on MidiEngine (cross-thread atomic); supply it to the protocol-agnostic queue.
    sendScheduler_.enqueuePageSelectIfNeeded(page, mode, settleMs, (uint8_t)(sysexID), force);
}

void MidiEngine::sendPageSelect(int page, int mode, bool force)
{
    // Route through the queue so display-nav page-selects don't interleave
    // with pending parameter messages. 0 ms settle — no parameter follows.
    enqueuePageSelectIfNeeded(page, mode, 0, force);
}

void MidiEngine::sendParameterToSynth(int page, int paramID, int absoluteValue, bool isButton) {
    // Block feedback: if a hardware knob/button update is being applied to the UI,
    // the slider onValueChange must not echo the value back to the synth.
    if (hardwareUpdateMode) return;
    leaveMultiEdit();

    // Notify listeners that a UI-initiated parameter change is about to be sent.
    {
        const juce::ScopedLock sl(listenerLock);
        for (auto* l : listeners)
            l->onParameterSentToSynth(page, paramID, absoluteValue, isButton);
    }

    int val_lo = absoluteValue & 0x7F;
    int val_hi = (absoluteValue >> 7) & 0x01;

    std::vector<uint8_t> paramSysex = {
        0xF0, 0x10, (uint8_t)(sysexID),
        0x0A, 0x00, (uint8_t)paramID, 0x00,
        0x00, 0x00, (uint8_t)val_lo, (uint8_t)val_hi,
        0xF7
    };

    int settleMs = isButton ? Oberheim::kButtonPageSettleMs : Oberheim::kSliderPageSettleMs;
    // Buttons always force mode=1; sliders deduplicate if the queued page already matches.
    enqueuePageSelectIfNeeded(page, isButton ? 1 : 0, settleMs, isButton);
    enqueueMessage(std::move(paramSysex), 0);
}

void MidiEngine::sendMidiMute()
{
    // Master -> MIDI -> Mute is a single-action page: selecting it triggers it.
    // force=true so a repeated click re-fires (enqueuePageSelectIfNeeded dedupes).
    sendPageSelect(Matrix12::PAGE_MIDI_MUTE, 0x00, /*force=*/true);
}

void MidiEngine::sendTuneAll()
{
    // Master -> Tune -> All (full autocalibration). The Tune-page soft-buttons are
    // NOT remotely pressable: hardware-confirmed that a received page-select navigates
    // the synth to the Tune page but the "page edit" (0A) button-press is ignored for
    // Master-section command buttons (that mechanism drives sound parameters only).
    // The one remote tune the synth honours is the MIDI Tune Request (F6), which the
    // Oberheim MIDI spec defines as "tune all" (autocal VCO freq/PW + VCF freq/res).
    // F6 is a one-byte System Common message, so send it directly rather than through
    // the SysEx queue. (There is no remote command for VCO-only tune.)
    if (midiOutputBackend_->isOpen())
        midiOutputBackend_->send(juce::MidiMessage(0xF6));
}

void MidiEngine::sendDisplayOff()
{
    uint8_t cmd = synthTypeIsMatrix12 ? 0x06 : 0x05;
    enqueueMessage({0xF0, 0x10, (uint8_t)sysexID, cmd, 0x00, 0xF7}, Oberheim::kDisplaySettleMs);
}

void MidiEngine::sendDisplayOn()
{
    uint8_t cmd = synthTypeIsMatrix12 ? 0x06 : 0x05;
    enqueueMessage({0xF0, 0x10, (uint8_t)sysexID, cmd, 0x02, 0xF7}, Oberheim::kDisplaySettleMs);
}

void MidiEngine::sendDisplayMessage(const juce::String& text, bool typewriter)
{
    // F0 10 [id] [cmd] 01 <80 bytes, uppercased + space-padded> F7 (86 bytes total).
    // Command byte and payload length verified against XpanderController.cs
    // SendDisplayMessageToSynth / DISPLAY_INTRO_LENGTH+MAX_DISPLAY_MESSAGE_LENGTH+1.
    auto buildTextMessage = [this](const juce::String& body) {
        uint8_t cmd = synthTypeIsMatrix12 ? 0x06 : 0x05;
        juce::String padded = body.toUpperCase().substring(0, 80).paddedRight(' ', 80);
        std::vector<uint8_t> msg;
        msg.reserve(86);
        msg.push_back(0xF0); msg.push_back(0x10); msg.push_back((uint8_t)sysexID);
        msg.push_back(cmd);  msg.push_back(0x01);
        for (int i = 0; i < 80; ++i)
            msg.push_back((uint8_t)padded[i]);
        msg.push_back(0xF7);
        return msg;
    };

    sendDisplayOff();
    sendDisplayOn();

    if (!typewriter)
    {
        enqueueMessage(buildTextMessage(text), Oberheim::kDisplaySettleMs);
        return;
    }

    // Typewriter: send growing left-substrings of the (already uppercased) text,
    // each still padded to the full 80 chars, kDisplayScrollMs apart.
    juce::String upper = text.toUpperCase().substring(0, 80);
    for (int i = 0; i <= upper.length(); ++i)
        enqueueMessage(buildTextMessage(upper.substring(0, i)), Oberheim::kDisplayScrollMs);
}

// page + subPage for each EnumModulationDestinations (0-46).
// Derived from XpanderConstants.PageSubPageForModulationDestination in C# reference.
struct ModDest { uint8_t page, subPage; };
static const ModDest kModDestTable[] = {
    {0x20,2},{0x20,5},{0x20,7},             // VCO1: FRQ, PW, VOL
    {0x21,2},{0x21,5},{0x21,7},             // VCO2: FRQ, PW, VOL
    {0x22,2},{0x22,3},{0x22,6},{0x22,7},    // VCF: FRQ, RES; VCA1, VCA2
    {0x30,2},{0x30,7},                      // LFO1: SPD, AMP
    {0x31,2},{0x31,7},                      // LFO2: SPD, AMP
    {0x32,2},{0x32,7},                      // LFO3: SPD, AMP
    {0x33,2},{0x33,7},                      // LFO4: SPD, AMP
    {0x34,2},{0x34,7},                      // LFO5: SPD, AMP
    {0x28,2},{0x28,3},{0x28,4},{0x28,6},{0x28,7}, // ENV1: DLY,ATK,DCY,REL,AMP
    {0x29,2},{0x29,3},{0x29,4},{0x29,6},{0x29,7}, // ENV2
    {0x2A,2},{0x2A,3},{0x2A,4},{0x2A,6},{0x2A,7}, // ENV3
    {0x2B,2},{0x2B,3},{0x2B,4},{0x2B,6},{0x2B,7}, // ENV4
    {0x2C,2},{0x2C,3},{0x2C,4},{0x2C,6},{0x2C,7}, // ENV5
    {0x23,2},{0x23,6},                      // FM_AMP, LAG_RATE
};
static const int kModDestCount = (int)(sizeof(kModDestTable) / sizeof(kModDestTable[0]));

int MidiEngine::destIndexForPageSubPage(int page, int subPage)
{
    for (int i = 0; i < kModDestCount; ++i)
        if (kModDestTable[i].page == page && kModDestTable[i].subPage == subPage)
            return i;
    return -1;
}

// Hardware front-panel mod-matrix edit message (cmd=0x0F), JUCE data[] (F0/F7 excluded):
//   data[0]=0x10 data[1]=id data[2]=0x0F data[3]=0x00
//   data[4]=idSource(slot 0-5) data[5]=0x00 data[6]=command data[7]=0x00
//   data[8]=valueLo data[9]=valueHi
// Destination is not carried in the message -- resolved from the caller's current
// page/subpage context via destIndexForPageSubPage. Matches the C# reference's
// IsModulationEditFollowsSysEx (XpanderController.MIDIEvents.cs).
bool MidiEngine::decodeModulationEditMessage(const uint8_t* data, int len,
                                             int rxPage, int rxSubPage, ModEdit& out)
{
    if (len < 10) return false;

    int destIndex = destIndexForPageSubPage(rxPage, rxSubPage);
    if (destIndex < 0) return false;

    out.destIndex = destIndex;
    out.idSource   = data[4];
    out.command    = (data[6] <= (int)ModEditCommand::SetSign)
                    ? (ModEditCommand)data[6] : ModEditCommand::Unknown;
    out.value      = decodeSysexValue(data[8], data[9]);
    return true;
}

void MidiEngine::addModulation(int sourceIndex, int destIndex, int amount, int idSourceForAmtAndSign) {
    leaveMultiEdit();


    if (sourceIndex < 0 || sourceIndex > 26 || destIndex < 0 || destIndex >= kModDestCount) {
        juce::String err = "MOD ASSIGN: invalid src=" + juce::String(sourceIndex)
                         + " dst=" + juce::String(destIndex);
        const juce::ScopedLock sl(listenerLock);
        DBG(err);
        for (auto* l : listeners) l->onStatusUpdate(err);
        return;
    }

    auto dest   = kModDestTable[destIndex];
    int  absAmt = std::abs(amount);
    auto id     = (uint8_t)(sysexID);
    // Clamp idSource to valid range; fall back to 0 if unknown.
    auto idSrc  = (uint8_t)(juce::jlimit(0, 5, idSourceForAmtAndSign >= 0 ? idSourceForAmtAndSign : 0));

    // Mod matrix SysEx format (outer cmd = 0x0F, vs 0x0A for regular params):
    //   F0 10 [id] 0x0F 0x00 [IDSource] 0x00 [modCmd] 0x00 [val_lo] 0x00 F7
    // ADDSOURCE always uses IDSource=0 (synth appends new source to next slot).
    // SETSIGN / SETUNSIGNEDVALUE use the actual assigned slot (idSourceForAmtAndSign).

    // ADDSOURCE (cmd=0x00): IDSource always 0x00
    std::vector<uint8_t> addSrc = {
        0xF0, 0x10, id, 0x0F, 0x00,
        0x00, 0x00, 0x00,
        0x00, (uint8_t)sourceIndex, 0x00, 0xF7
    };
    // SETSIGN (cmd=0x07)
    std::vector<uint8_t> setSign = {
        0xF0, 0x10, id, 0x0F, 0x00,
        idSrc, 0x00, 0x07,
        0x00, (uint8_t)(amount < 0 ? 1 : 0), 0x00, 0xF7
    };
    // SETUNSIGNEDVALUE (cmd=0x03)
    std::vector<uint8_t> setAmt = {
        0xF0, 0x10, id, 0x0F, 0x00,
        idSrc, 0x00, 0x03,
        0x00, (uint8_t)absAmt, 0x00, 0xF7
    };

    enqueuePageSelectIfNeeded(dest.page, dest.subPage, Oberheim::kSliderPageSettleMs);
    enqueueMessage(std::move(addSrc), absAmt > 0 ? Oberheim::kModCmdGapMs : 0);
    if (absAmt > 0) {
        enqueueMessage(std::move(setSign), Oberheim::kModCmdGapMs);
        enqueueMessage(std::move(setAmt), 0);
    }

    juce::String msg = "MOD ASSIGN: src=" + juce::String(sourceIndex)
                     + " dst=" + juce::String(destIndex)
                     + " amt=" + juce::String(amount)
                     + " idSrc=" + juce::String((int)idSrc);
    const juce::ScopedLock sl(listenerLock);
    DBG(msg);
    for (auto* l : listeners) l->onStatusUpdate(msg);
}

void MidiEngine::removeModulation(int sourceIndex, int destIndex, int idSource) {
    leaveMultiEdit();

    if (sourceIndex < 0 || sourceIndex > 26 || destIndex < 0 || destIndex >= kModDestCount) return;

    auto dest  = kModDestTable[destIndex];
    auto id    = (uint8_t)(sysexID);
    auto idSrc = (uint8_t)(juce::jlimit(0, 5, idSource >= 0 ? idSource : 0));

    // DELETESOURCE (cmd=0x01) truly removes the hardware slot. Hardware renumbers higher
    // slots downward automatically; our decrementIdSourceAfterRemove mirrors this.
    // (Using SETUNSIGNEDVALUE=0 only zeroes the amount — the ghost slot remains, causing
    // subsequent ADDSOURCE to land at slot 1 while our IDSource tracking expects slot 0.)
    std::vector<uint8_t> delSrc = {
        0xF0, 0x10, id, 0x0F, 0x00,
        idSrc, 0x00, 0x01,   // cmd = DELETESOURCE
        0x00, 0x00, 0x00, 0xF7
    };

    enqueuePageSelectIfNeeded(dest.page, dest.subPage, Oberheim::kSliderPageSettleMs);
    enqueueMessage(std::move(delSrc), 0);

    juce::String msg = "MOD REMOVE: src=" + juce::String(sourceIndex)
                     + " dst=" + juce::String(destIndex)
                     + " idSrc=" + juce::String((int)idSrc);
    const juce::ScopedLock sl(listenerLock);
    DBG(msg);
    for (auto* l : listeners) l->onStatusUpdate(msg);
}

bool MidiEngine::shouldCoalesceModAmount(juce::uint32 now, juce::uint32 lastSendTime, int throttleMs)
{
    auto elapsed = (juce::int32)(now - lastSendTime);
    return elapsed >= 0 && elapsed <= throttleMs;
}

juce::String MidiEngine::chooseAutoOutput(const juce::String& detectedInputName,
                                           const juce::StringArray& availableOutputs)
{
    if (availableOutputs.contains(detectedInputName))
        return detectedInputName;
    if (availableOutputs.size() == 1)
        return availableOutputs[0];
    return {};
}

void MidiEngine::sendModAmountNow(int destIndex, int idSource, int newAmount)
{
    leaveMultiEdit();

    int absAmt = std::abs(newAmount);
    auto dest  = kModDestTable[destIndex];
    auto id    = (uint8_t)(sysexID);
    auto src   = (uint8_t)idSource;

    std::vector<uint8_t> setSign = {
        0xF0, 0x10, id, 0x0F, 0x00,
        src, 0x00, 0x07,   // cmd = SETSIGN
        0x00, (uint8_t)(newAmount < 0 ? 1 : 0), 0x00, 0xF7
    };
    std::vector<uint8_t> setAmt = {
        0xF0, 0x10, id, 0x0F, 0x00,
        src, 0x00, 0x03,   // cmd = SETUNSIGNEDVALUE
        0x00, (uint8_t)absAmt, 0x00, 0xF7
    };

    // No gap between SETSIGN and SETUNSIGNEDVALUE here — the slot already exists.
    // A 50ms gap here causes rapid knob-drag events to stack up settle delays (500ms+ backlog).
    // The flood risk that gap was originally meant to prevent a different way is now handled
    // by the caller's throttle/coalesce gate (changeModulationAmount), not a per-message delay.
    enqueuePageSelectIfNeeded(dest.page, dest.subPage, Oberheim::kModCmdGapMs);
    enqueueMessage(std::move(setSign), 0);
    enqueueMessage(std::move(setAmt), 0);

    lastModAmountSendTime_ = juce::Time::getMillisecondCounter();

    juce::String msg = "MOD CHANGE AMT: dest=" + juce::String(destIndex)
                     + " idSrc=" + juce::String(idSource)
                     + " amt=" + juce::String(newAmount);
    const juce::ScopedLock sl(listenerLock);
    DBG(msg);
    for (auto* l : listeners) l->onStatusUpdate(msg);
}

void MidiEngine::changeModulationAmount(int destIndex, int idSource, int newAmount) {
    if (destIndex < 0 || destIndex >= kModDestCount) return;

    // A fast slider drag can call this dozens of times a second. Sending every intermediate
    // value as its own SETSIGN+SETUNSIGNEDVALUE pair (zero delay between them, by design --
    // see sendModAmountNow) floods the synth's MIDI IN faster than its UART/firmware can keep
    // up, observed as a temporary hardware lockup that self-recovers once the flood stops
    // (found 2026-07-13, especially reproducible on VCA1/VCA2 Vol). Only the latest value
    // within a throttle window is ever actually sent -- intermediate drag ticks are coalesced.
    auto now = juce::Time::getMillisecondCounter();
    if (shouldCoalesceModAmount(now, lastModAmountSendTime_, Oberheim::kModCmdGapMs))
    {
        pendingModAmount_ = { true, destIndex, idSource, newAmount };
        return;
    }
    sendModAmountNow(destIndex, idSource, newAmount);
}

std::vector<uint8_t> MidiEngine::buildChangeSourceMessage(uint8_t sysexId, uint8_t idSource, uint8_t newSource)
{
    return {
        0xF0, 0x10, sysexId, 0x0F, 0x00,
        idSource, 0x00, 0x02,   // cmd = CHANGESOURCE
        0x00, newSource, 0x00, 0xF7
    };
}

void MidiEngine::changeModulationSource(int destIndex, int idSource, int newSourceIndex) {
    leaveMultiEdit();

    if (destIndex < 0 || destIndex >= kModDestCount
        || newSourceIndex < 0 || newSourceIndex > 26) return;

    auto dest = kModDestTable[destIndex];
    auto msg  = buildChangeSourceMessage((uint8_t)(sysexID), (uint8_t)idSource, (uint8_t)newSourceIndex);

    enqueuePageSelectIfNeeded(dest.page, dest.subPage, Oberheim::kSliderPageSettleMs);
    enqueueMessage(std::move(msg), 0);

    juce::String msg2 = "MOD CHANGE SOURCE: dest=" + juce::String(destIndex)
                      + " idSrc=" + juce::String(idSource)
                      + " newSrc=" + juce::String(newSourceIndex);
    const juce::ScopedLock sl(listenerLock);
    DBG(msg2);
    for (auto* l : listeners) l->onStatusUpdate(msg2);
}

void MidiEngine::addListener(Listener* l) {
    const juce::ScopedLock sl(listenerLock);
    jassert(l->midiEngineRef_.get() == nullptr);  // catch double-registration
    l->midiEngineRef_ = this;
    listeners.push_back(l);
}

void MidiEngine::removeListener(Listener* l) {
    const juce::ScopedLock sl(listenerLock);
    l->midiEngineRef_ = nullptr;
    listeners.erase(std::remove(listeners.begin(), listeners.end(), l), listeners.end());
}

// ---------------------------------------------------------------------------
// CC automation table
// ---------------------------------------------------------------------------

void MidiEngine::setCcMap(int cc, int paramId)
{
    if (cc < 0 || cc >= 128) return;
    CcMappedParam slot;
    slot.paramId = paramId;
    if (paramId >= 0) {
        for (const auto& p : XpanderParams) {
            if (p.id == paramId) {
                slot.page     = p.page;
                slot.paramCol = p.paramCol;
                slot.min      = p.min;
                slot.max      = p.max;
                break;
            }
        }
    }
    const juce::ScopedLock sl(listenerLock);
    ccMap_[(size_t)cc] = slot;
}

int MidiEngine::getCcMap(int cc) const
{
    if (cc < 0 || cc >= 128) return -1;
    const juce::ScopedLock sl(listenerLock);
    return ccMap_[(size_t)cc].paramId;
}

bool MidiEngine::applyCcMapping(int cc, int ccVal)
{
    if (cc < 0 || cc >= 128) return false;
    CcMappedParam slot;
    { const juce::ScopedLock sl(listenerLock); slot = ccMap_[(size_t)cc]; }
    if (slot.paramId < 0 || slot.page < 0) return false;

    int range  = slot.max - slot.min;
    int scaled = (range == 1)
               ? (ccVal > 63 ? 1 : 0)
               : slot.min + (int)std::round(ccVal * (double)range / 127.0);
    scaled = juce::jlimit(slot.min, slot.max, scaled);

    // UI display stays fully live -- no hardware risk, so this updates on every call
    // regardless of the send throttle below.
    broadcastParameterChange(slot.page, slot.paramCol, scaled, false, false);

    // Actually send the new value to the synth -- found missing via real-world Logic
    // testing (2026-09-21): broadcastParameterChange alone only updates the on-screen
    // widget, under setHardwareUpdateMode(true) (EditorTabComponent::onParameterChangedFromHardware).
    // That guard exists to stop a genuinely hardware-echoed value from being re-sent as
    // an infinite loop -- but a CC from a controller/DAW is not an echo, it's a new
    // value that needs to reach the synth, same as a UI knob drag.
    //
    // Throttled the same way as changeModulationAmount's rapid-drag coalescing: a
    // continuously-running CC source (a DAW's own MIDI FX LFO) can generate far more
    // values/sec than 1980s Oberheim firmware can absorb -- confirmed by a real Matrix-12
    // lockup during testing (2026-09-21), recovered only by power-cycling the unit.
    // applyCcMapping now only ever runs from timerCallback (message thread) regardless of
    // whether the CC arrived via external MIDI input or a DAW host's own plugin buffer --
    // see the call sites, both of which defer through pushHostControllerValue.
    //
    // The throttle gate (lastCcSendTime_) is shared across every mapped CC, not per-CC --
    // see its declaration in MidiEngine.h for why (two CCs on different pages need a
    // page-select + settle on every alternation between them; an independent per-CC
    // throttle doesn't bound their combined rate). pendingCcSend_ itself stays per-CC so
    // this one's update is never silently dropped by another CC's -- it just waits its
    // turn for the next timerCallback flush (see the pendingCcSend_ loop there).
    auto now = juce::Time::getMillisecondCounter();
    if (shouldCoalesceModAmount(now, lastCcSendTime_, Oberheim::kCcSendThrottleMs))
    {
        pendingCcSend_[(size_t)cc] = { true, slot.page, slot.paramCol, scaled };
    }
    else
    {
        lastCcSendTime_ = now;
        sendParameterToSynth(slot.page, slot.paramCol, scaled, false);
    }
    return true;
}

void MidiEngine::pushHostControllerValue(int cc, int value)
{
    if (cc < 0 || cc >= 128) return;
    pendingHostCc_[(size_t)cc].store(juce::jlimit(0, 127, value), std::memory_order_relaxed);
}

void MidiEngine::saveCcMap(juce::PropertiesFile& props) const
{
    juce::String val;
    const juce::ScopedLock sl(listenerLock);
    for (int i = 0; i < 128; ++i) {
        if (i > 0) val += ",";
        val += juce::String(ccMap_[(size_t)i].paramId);
    }
    props.setValue("ccMap", val);
}

void MidiEngine::loadCcMap(juce::PropertiesFile& props)
{
    juce::String saved = props.getValue("ccMap");
    if (saved.isEmpty()) return;
    auto tokens = juce::StringArray::fromTokens(saved, ",", "");
    for (int i = 0; i < juce::jmin(128, tokens.size()); ++i)
        setCcMap(i, tokens[i].trim().getIntValue());
}

// ---------------------------------------------------------------------------
// SysEx sub-handlers (called from handleIncomingMidiMessage — MIDI thread)
// getSysExData() layout (indices relative to the pointer passed as `data`):
//   [0]=0x10 (mfr)  [1]=deviceID  [2]=cmd  [3..]=payload
// ---------------------------------------------------------------------------

void MidiEngine::handlePageSelect(const uint8_t* data, juce::String& logMsg)
{
    currentRxPage    = data[3];
    currentRxSubPage = data[4];
    logMsg += juce::String::formatted(" [PageSelect page=0x%02x mode=%d]",
                                      (int)data[3], (int)data[4]);
}

// Parameter change: getSysExData=[10 id 0A 00 col 00 delta_lo delta_hi abs_lo abs_hi]
//   col < 0x18  → button/absolute: value at data[8]/data[9]
//   col >= 0x18 → rotary delta:    value at data[6]/data[7]; actual col = col - 0x10
//   Exception: col=0x1A on LFO pages subpage 1 = LFO_RETRIG_MODE (no subtract)
void MidiEngine::handleParameterChange(const uint8_t* data, int /*len*/, juce::String& logMsg)
{
    // Prefer a page-select from hardware; fall back to the last page XpandrLink sent.
    const int rxPage = currentRxPage.load();
    int effectivePage = (rxPage >= 0) ? rxPage : lastSentPage.load();
    if (effectivePage < 0) {
        logMsg += " [ParamChange DROPPED — page unknown; touch a parameter in the editor or press a page button on hardware]";
        return;
    }

    int paramCol = data[4];
    int val_lo, val_hi;
    bool isDelta = false;

    if (paramCol >= 0x18) {
        isDelta = true;
        val_lo  = data[6];
        val_hi  = data[7];
        // LFO retrig mode: col=0x1A on an LFO page (0x30-0x34) with button subpage — no subtract.
        bool isLfoRetrig = (paramCol == 0x1A)
                        && (effectivePage >= 0x30 && effectivePage <= 0x34)
                        && (currentRxSubPage == 1);
        if (!isLfoRetrig)
            paramCol -= 0x10;
    } else {
        val_lo = data[8];
        val_hi = data[9];
    }

    int value = ((val_hi & 0x01) != 0) ? -(0x80 - val_lo) : val_lo;
    logMsg += juce::String::formatted(" [Param page=0x%02x col=0x%02x val=%d%s]",
                                      effectivePage, paramCol, value,
                                      isDelta ? " delta" : "");

    for (auto s : { MultiSnapshot::Transpose, MultiSnapshot::Volume, MultiSnapshot::Pan })
        if (effectivePage == MultiSnapshot::pageOf(s))
        {
            const int voice = paramCol - 0x08;
            if (!multiLive_ || voice < 0 || voice >= MultiSnapshot::kNumVoices) return;
            const juce::ScopedLock sl(listenerLock);
            currentMulti_.set(s, voice, isDelta ? currentMulti_.get(s, voice) + value : value);
            for (auto* l : listeners) l->onMultiSettingsChanged();
            return;
        }

    const juce::ScopedLock sl(listenerLock);
    // Mirror the effectivePage fallback: use lastSentMode when hardware hasn't sent a
    // page-select yet (currentRxSubPage == -1).
    const int rxSubPage = currentRxSubPage.load();
    int effectiveSubPage = (rxSubPage >= 0) ? rxSubPage : lastSentMode.load();
    bool isButtonSubpage = (effectiveSubPage == 1);
    for (auto* l : listeners)
        l->onParameterChangedFromHardware(effectivePage, paramCol, value, isDelta, isButtonSubpage);
}

// Single patch dump: getSysExData=[10 id 01 00 progNum packed[0..391]], len=397
void MidiEngine::handlePatchDump(const uint8_t* data, int len, juce::String& logMsg)
{
    if (captureForMultiRead(data, len)) { logMsg += " -> MULTI READ"; return; }

    if (len == 397 && data[3] == 0x00) {
        // Reading back a voice whose sound is unchanged: keep the name it has in the plugin.
        // Saving or renaming there doesn't reach the synth's edit buffer.
        std::vector<uint8_t> named(data, data + len);
        if (const int v = readingVoice_; v >= 0 && data[4] == Oberheim::kScratchpadProgram)
            keepPluginName(v, named);
        data = named.data();

        const uint8_t* packed = data + 5;  // 392 packed bytes
        std::vector<uint8_t> raw(196);
        for (int i = 0; i < 196; ++i)
            raw[i] = unpackSysexByte(packed[2 * i], packed[2 * i + 1]);

        // Authoritative: sync currentProgram so subsequent nav SysEx deltas compute correctly.
        currentProgram = (int)data[4];

        // The dump a voice read was waiting for: that voice is now selected and known.
        bool voiceArrived = false;
        if (data[4] == Oberheim::kScratchpadProgram)
            if (const int v = readingVoice_.exchange(-1); v >= 0)
            {
                activeVoice_ = v;
                voiceArrived = true;
            }

        const juce::ScopedLock sl(listenerLock);
        lastPatchSysexCache.clear();
        lastPatchSysexCache.push_back(0xF0);
        for (int i = 0; i < len; ++i) lastPatchSysexCache.push_back(data[i]);
        lastPatchSysexCache.push_back(0xF7);
        lastDecodedPatchCache = raw;
        ++patchGeneration_;
        for (auto* l : listeners) l->onPatchReceived(raw, (int)data[4]);
        if (voiceArrived) updateMultiVoice(activeVoice_, lastPatchSysexCache);
        if (voiceArrived)
            for (auto* l : listeners) l->onVoiceStateChanged(false);
        logMsg += " -> PATCH OK (prog=" + juce::String((int)data[4]) + ")";
    } else {
        logMsg += " [PATCH-FORMAT-MISMATCH: len=" + juce::String(len)
                + " expected=397, data[3]=0x" + juce::String::toHexString(data[3])
                + " expected=0x00]";
    }
}

// Modulation routing change from hardware (cmd=0x0F, front-panel mod-matrix edit).
// If we sent a mod command recently this is our own echo -- suppress it. This matters
// more than it used to: previously a spurious echo only triggered a wasteful (harmless)
// patch redump; now it would cause an actual double-apply of an incremental edit (e.g.
// our own DIAL +1 re-applied on top of the optimistic update we already made locally).
//
// A "Get Patch" dump request does NOT reflect front-panel mod-matrix edits on real
// hardware -- live capture proved the dump always returns stale mod-matrix bytes no
// matter how long you wait after an edit. So this decodes the edit message directly
// instead of requesting a resync dump, matching the C# reference's
// HandleModulationEditFromSynth (XpanderController.MIDIEvents.cs).
void MidiEngine::handleModRouting(const uint8_t* data, int len, juce::String& logMsg)
{
    logMsg += " [ModRouting]";
    auto elapsed = (juce::int32)(juce::Time::getMillisecondCounter() - lastModSentTime_);
    if (elapsed >= 0 && elapsed < 75) {
        logMsg += " [echo-suppressed]";
        return;
    }

    ModEdit edit;
    if (!decodeModulationEditMessage(data, len, currentRxPage.load(), currentRxSubPage.load(), edit)) {
        logMsg += " [undecodable — dest unknown or wrong length; dropped]";
        return;
    }
    logMsg += juce::String::formatted(" dest=%d slot=%d cmd=%d val=%d",
                                      edit.destIndex, edit.idSource, (int)edit.command, edit.value);

    const juce::ScopedLock sl(listenerLock);
    for (auto* l : listeners) l->onModulationEditFromHardware(edit);
}

// Front-panel patch navigation (+/- buttons):
// UP:   F0 10 [id] 0E 04 F7  DOWN: F0 10 [id] 0E 08 F7
void MidiEngine::handleProgramNav(const uint8_t* data, juce::String& logMsg)
{
    if (activeVoice_ < 0) multiLive_ = false;   // another multi was chosen on the panel
    int delta = 0;
    if      (data[3] == 0x04) { delta = +1; logMsg += " ProgramChangeUP"; }
    else if (data[3] == 0x08) { delta = -1; logMsg += " ProgramChangeDOWN"; }
    if (delta != 0) {
        currentProgram = juce::jlimit(0, 99, currentProgram + delta);
        const juce::ScopedLock sl(listenerLock);
        for (auto* l : listeners) l->onProgramChangeReceived(currentProgram);
    }
}

// ---------------------------------------------------------------------------

uint8_t MidiEngine::unpackSysexByte(uint8_t lo, uint8_t hi)
{
    return (uint8_t)(((hi & 0x01) << 7) | (lo & 0x7F));
}

// Decode the two sign-magnitude bytes the Xpander/Matrix-12 uses for parameter values.
// val_hi==1 signals a negative value: value = -(0x80 - val_lo).
// val_hi==0: value = val_lo.
int MidiEngine::decodeSysexValue(uint8_t val_lo, uint8_t val_hi)
{
    return ((val_hi & 0x01) != 0) ? -(0x80 - (int)val_lo) : (int)val_lo;
}

bool MidiEngine::loadPatchFromFile(const juce::File& f)
{
    juce::MemoryBlock fileData;
    if (!f.loadFileAsData(fileData)) return false;

    return loadPatchFromMemory(static_cast<const uint8_t*>(fileData.getData()),
                               fileData.getSize());
}

bool MidiEngine::loadPatchFromMemory(const uint8_t* bytes, size_t sz)
{
    if (bytes == nullptr) return false;

    // A valid single-patch SysEx is exactly 399 bytes: F0 + 397 sysex bytes + F7.
    // Scan tolerantly in case the buffer has leading/trailing null padding.
    for (size_t i = 0; i + 399 <= sz; ++i)
    {
        if (bytes[i] != 0xF0) continue;
        if (bytes[i + 398] != 0xF7) continue;

        const uint8_t* d = bytes + i + 1;  // 397 bytes after F0
        // Validate: mfr=0x10, cmd=0x01, reserved=0x00
        if (d[0] != 0x10 || d[2] != 0x01 || d[3] != 0x00) continue;

        const uint8_t* packed = d + 5;  // 392 packed bytes
        std::vector<uint8_t> raw(196);
        for (int j = 0; j < 196; ++j)
            raw[j] = unpackSysexByte(packed[2 * j], packed[2 * j + 1]);

        const juce::ScopedLock sl(listenerLock);
        lastPatchSysexCache.assign(bytes + i, bytes + i + 399);
        lastDecodedPatchCache = raw;
        ++patchGeneration_;
        for (auto* l : listeners) l->onPatchReceived(raw, (int)d[4]);
        return true;
    }
    return false;
}

bool MidiEngine::loadInitPatch()
{
    return loadPatchFromMemory(reinterpret_cast<const uint8_t*>(BinaryData::InitPatch_syx),
                               (size_t)BinaryData::InitPatch_syxSize);
}

bool MidiEngine::hasCachedPatch()
{
    const juce::ScopedLock sl(listenerLock);
    return !lastPatchSysexCache.empty();
}

bool MidiEngine::savePatchToFile(const juce::File& f)
{
    const juce::ScopedLock sl(listenerLock);
    if (lastPatchSysexCache.empty()) return false;
    return f.replaceWithData(lastPatchSysexCache.data(), lastPatchSysexCache.size());
}

void MidiEngine::setCachedPatch(const std::vector<uint8_t>& sysex399)
{
    if (sysex399.size() != 399) return;
    const juce::ScopedLock sl(listenerLock);
    lastPatchSysexCache = sysex399;
    ++patchGeneration_;
}

bool MidiEngine::setEditedPatch(const std::vector<uint8_t>& sysex399, int generation)
{
    if (sysex399.size() != 399) return false;
    const juce::ScopedLock sl(listenerLock);
    if (generation != patchGeneration_) return false;
    lastPatchSysexCache = sysex399;
    updateMultiVoice(activeVoice_, sysex399);
    return true;
}

// `body` is a patch dump without F0/F7.
void MidiEngine::keepPluginName(int voice, std::vector<uint8_t>& body) const
{
    const juce::ScopedLock sl(listenerLock);
    const auto& known = currentMulti_.voices[(size_t)voice];
    constexpr int nameAt = 5 + 188 * 2;
    if (!multiLive_ || known.size() != 399 || body.size() != 397
        || !std::equal(body.begin() + 5, body.begin() + nameAt, known.begin() + 6)) return;
    std::copy(known.begin() + 1 + nameAt, known.end() - 1, body.begin() + nameAt);
}

void MidiEngine::broadcastCachedPatch()
{
    std::vector<uint8_t> raw;
    const juce::ScopedLock sl(listenerLock);
    // lastPatchSysexCache layout: [F0, 10, id, 01, 00, progNum, packed[0..391], F7]
    if (lastPatchSysexCache.size() != 399) return;
    const uint8_t* packed = lastPatchSysexCache.data() + 6;
    raw.resize(196);
    for (int i = 0; i < 196; ++i)
        raw[i] = unpackSysexByte(packed[2 * i], packed[2 * i + 1]);
    lastDecodedPatchCache = raw;
    ++patchGeneration_;
    int progNum = (int)lastPatchSysexCache[5];
    for (auto* l : listeners)
        l->onPatchReceived(raw, progNum);
}

void MidiEngine::sendProgramChange(int programNumber)
{
    if (midiOutputBackend_->isOpen()) {
        // Keep currentProgram in sync so subsequent nav SysEx deltas compute correctly.
        if (programNumber >= 0 && programNumber < 100)
            currentProgram = programNumber;
        // MIDI channel 1 (0x00 wire value); matches Xpander/Matrix-12 default channel
        midiOutputBackend_->send(juce::MidiMessage::programChange(1, programNumber));
        juce::String logMsg = "TX: ProgramChange prog=" + juce::String(programNumber);
        const juce::ScopedLock sl(listenerLock);
        for (auto* l : listeners) {
            l->onMidiActivity(false);
            DBG(logMsg);
            l->onStatusUpdate(logMsg);
        }
    }
}

void MidiEngine::requestPatchDump(int programNumber)
{
    // F0 10 [sysexID] 00 00 [progNum] F7
    std::vector<unsigned char> req = {
        0xF0, 0x10, (unsigned char)sysexID,
        0x00, 0x00, (unsigned char)programNumber,
        0xF7
    };
    sendSysex(req);
    juce::String logMsg = "TX: PatchDumpRequest id=" + juce::String((int)sysexID)
                        + " prog=" + juce::String(programNumber);
    const juce::ScopedLock sl(listenerLock);
    DBG(logMsg);
    for (auto* l : listeners) l->onStatusUpdate(logMsg);
}

// Keep the current multi's copy of a voice in step with what was loaded into it or read back.
void MidiEngine::updateMultiVoice(int voice, const std::vector<uint8_t>& sysex399)
{
    if (!multiLive_ || voice < 0 || voice >= MultiSnapshot::kNumVoices || sysex399.size() != 399) return;
    const juce::ScopedLock sl(listenerLock);
    currentMulti_.voices[(size_t)voice] = sysex399;
    for (auto* l : listeners) l->onMultiSettingsChanged();
}

void MidiEngine::sendPatchToSynth()
{
    leaveMultiEdit();

    // Copy the cache under the lock, then work outside the lock.
    std::vector<uint8_t> cache;
    {
        const juce::ScopedLock sl(listenerLock);
        cache = lastPatchSysexCache;
    }
    if (cache.size() != 399) return;

    if (multiLive_ && multiOp_ == MultiOp::idle && readingVoice_ < 0)
    {
        if (activeVoice_ < 0)
        {
            // With the multi selected, the program change would recall multi 99 instead.
            notifyMultiState(true, "Choose a voice (1-6) at the top first, then load the patch into it.\n\n"
                                   "Nothing was sent to the synth.");
            return;
        }
        updateMultiVoice(activeVoice_, cache);
    }

    // Update device-ID byte (index 2) to match the currently selected sysexID
    // before sending, in case the cache was loaded from a file with a different ID.
    cache[2] = (uint8_t)sysexID;

    // BUG-32: never overwrite the patch's own stored slot on the synth. Redirect the
    // outgoing dump (and the activating program-change) to a dedicated scratchpad slot
    // so loading/auditioning patches leaves all the user's other memory slots intact.
    // We mutate only this local copy — lastPatchSysexCache (and savePatchToFile) keep
    // the original program number.
    const int progNum = Oberheim::kScratchpadProgram;
    cache[5] = (uint8_t)progNum;

    juce::String logMsg = "TX: PatchToSynth id=" + juce::String((int)sysexID)
                        + " prog=" + juce::String(progNum) + " (scratchpad)";
    {
        const juce::ScopedLock sl(listenerLock);
        for (auto* l : listeners) {
            DBG(logMsg);
            l->onStatusUpdate(logMsg);
            l->onPatchSentToSynth(progNum);
        }
    }

    // C# reference: after the dump SysEx the hardware needs a Program Change
    // to select/activate the patch (mirrors SendFullToneToSynthIntoProgram).
    enqueueMessage(std::move(cache), Oberheim::kPatchSendSettleMs);
    // In a multi, let the voice finish recalling before another voice can be selected.
    enqueueAction([this, progNum] { sendProgramChange(progNum); },
                  isVoiceMode() ? Oberheim::kVoiceLoadSettleMs : 0);
}

void MidiEngine::sendPatchBytesToSlot(const std::vector<uint8_t>& sysex399, int targetSlot)
{
    leaveMultiEdit();

    if (sysex399.size() != 399) return;
    std::vector<uint8_t> data = sysex399;
    data[2] = (uint8_t)sysexID;
    int slot = juce::jlimit(0, 99, targetSlot);
    data[5] = (uint8_t)slot;
    enqueueMessage(std::move(data), Oberheim::kPatchSendSettleMs);
    // 150 ms delay after the program-change gives the hardware time to process
    // each dump before the next arrives (matches C# DELAY_BETWEEN_ALL_DATA_DUMP_SEND_SINGLE_PATCH).
    enqueueAction([this, slot] { sendProgramChange(slot); }, 150);
}

void MidiEngine::sendAllNotesOff()
{
    // Every channel: on firmware 1.4+ an All Notes Off only releases notes that arrived on
    // that same channel, so channel 1 alone missed voices played on their own channels.
    if (!midiOutputBackend_->isOpen()) return;

    // Editing one voice of a multi: leave the other five playing.
    if (const int voice = activeVoice_; voice >= 0)
    {
        midiOutputBackend_->send(juce::MidiMessage::allNotesOff(voice + 1));
        return;
    }
    for (int ch = 1; ch <= 16; ++ch)
        midiOutputBackend_->send(juce::MidiMessage::allNotesOff(ch));
}

bool MidiEngine::selectVoice(int voice)
{
    if (voice < 0 || voice >= Oberheim::kNumVoices) return false;
    if (!midiOutputBackend_->isOpen() || readingVoice_ >= 0 || multiOp_ != MultiOp::idle) return false;

    flushEdits();        // the voice being left keeps its last edits
    leaveMultiEdit(false);
    panelVoice_     = -1;
    followPanel_    = true;
    activeVoice_    = -1;      // nothing is safely selected until the dump arrives
    readingVoice_   = voice;
    voiceReadStart_ = juce::Time::getMillisecondCounter();

    enqueueExclusiveVoice(voice);
    enqueueMessage({ 0xF0, 0x10, (uint8_t)sysexID, 0x07, (uint8_t)Oberheim::kScratchpadProgram, 0xF7 },
                   Oberheim::kVoiceStoreGapMs);
    enqueueAction([this] { requestPatchDump(Oberheim::kScratchpadProgram); }, 0);

    notifyVoiceState(false);
    return true;
}

void MidiEngine::pressButton(int mask, int gapMs)
{
    enqueueMessage({ 0xF0, 0x10, (uint8_t)sysexID, 0x0D,
                     (uint8_t)(mask & 0x7F), (uint8_t)(mask >> 7), 0xF7 }, gapMs);
    // The buttons can move the synth to another page.
    sendScheduler_.forgetPage();
}

// Multi selected, no voice, never COMPARE: the voice press guarantees we are inside Patch
// Edit, where MULTI only means "back to the multi".
void MidiEngine::enqueueMultiSelected()
{
    pressButton(0x04);
    pressButton(0x02);
}

void MidiEngine::enqueueExclusiveVoice(int voice)
{
    pressButton(0x04 << voice);
    pressButton(0x02);
    pressButton(0x04 << voice);
}

// ---------------------------------------------------------------------------
// Whole-multi read and load
// ---------------------------------------------------------------------------
void MidiEngine::notifyMultiState(bool finished, const juce::String& error)
{
    const juce::ScopedLock sl(listenerLock);
    for (auto* l : listeners) l->onMultiStateChanged(finished, error);
}

juce::String MidiEngine::readMulti(bool settingsOnly, int voiceAfter)
{
    if (!midiOutputBackend_->isOpen()) return "Choose the synth's MIDI output in the MIDI pane first.";
    if (synthTypeIsMatrix12)           return "Multis are only supported on the Xpander for now.";
    if (readingVoice_ >= 0 || multiOp_ != MultiOp::idle) return "The synth is busy. Try again in a moment.";

    flushEdits();
    leaveMultiEdit(false);
    voiceBeforeMulti_ = activeVoice_;
    voiceAfterMulti_  = voiceAfter;
    multiSettingsOnly_ = settingsOnly && multiLive_;
    activeVoice_ = -1;
    panelVoice_  = -1;
    followPanel_ = true;
    multiWork_   = {};
    multiOp_     = MultiOp::reading;
    beginMultiReadStep(0);
    return {};
}

void MidiEngine::beginMultiReadStep(int step)
{
    {
        const juce::ScopedLock sl(listenerLock);
        multiRx_.clear();
        multiStep_ = step;
    }
    multiStepStart_ = juce::Time::getMillisecondCounter();

    const auto id   = (uint8_t)sysexID;
    const auto slot = (uint8_t)Oberheim::kScratchpadProgram;
    if (step == 0) enqueueMultiSelected(); else enqueueExclusiveVoice(step - 1);
    // STORE saves whatever is selected: the multi itself, or the one voice as a single patch.
    enqueueMessage({ 0xF0, 0x10, id, 0x07, slot, 0xF7 }, Oberheim::kVoiceStoreGapMs);
    enqueueMessage({ 0xF0, 0x10, id, 0x00, (uint8_t)(step == 0 ? 1 : 0), slot, 0xF7 }, 0);
    notifyMultiState(false, {});
}

// MIDI thread. Takes only the dump the current step is waiting for.
bool MidiEngine::captureForMultiRead(const uint8_t* data, int len)
{
    if (multiOp_ != MultiOp::reading) return false;
    const juce::ScopedLock sl(listenerLock);
    const bool wantSettings = multiStep_ == 0;
    if (len != (wantSettings ? MultiSnapshot::kMessageBytes - 2 : 397)
        || data[3] != (wantSettings ? 1 : 0) || data[4] != Oberheim::kScratchpadProgram) return false;
    multiRx_.assign(data, data + len);
    return true;
}

void MidiEngine::updateMultiState(juce::uint32 now)
{
    if (multiOp_ == MultiOp::idle) return;
    const auto elapsed = (juce::int32)(now - multiStepStart_);

    if (multiOp_ == MultiOp::loading)
    {
        // Every step is timed, so this only trips if the queue was wiped (port changed).
        if (elapsed > 10000) finishMultiOp("Loading the multi was interrupted.");
        return;
    }

    std::vector<uint8_t> rx;
    {
        const juce::ScopedLock sl(listenerLock);
        rx.swap(multiRx_);
    }
    const int step = multiStep_;
    if (rx.empty())
    {
        if (elapsed > voiceReadTimeoutMs_)
            finishMultiOp("The synth didn't answer when asked for "
                          + (step == 0 ? juce::String("the multi settings") : "voice " + juce::String(step))
                          + ".\n\nCheck the cable from its MIDI OUT and the input chosen in the MIDI pane.");
        return;
    }

    if (step == 0)
    {
        multiWork_.readSettings(rx.data(), (int)rx.size());
        if (multiSettingsOnly_)
        {
            const auto known = getCurrentMulti();
            multiWork_.voices = known.voices;
            std::copy(known.settings.begin(), known.settings.begin() + 18, multiWork_.settings.begin());
        }
    }
    else
    {
        keepPluginName(step - 1, rx);
        auto& v = multiWork_.voices[(size_t)(step - 1)];
        v.push_back(0xF0);
        v.insert(v.end(), rx.begin(), rx.end());
        v.push_back(0xF7);
    }
    if (step < MultiSnapshot::kNumVoices && !multiSettingsOnly_) { beginMultiReadStep(step + 1); return; }

    if (!multiWork_.isValid()) { finishMultiOp("The synth sent an incomplete multi."); return; }
    setCurrentMulti(multiWork_);
    multiLive_ = true;

    // Leave the synth as it was: the same voice selected, or the multi itself.
    const int before = voiceBeforeMulti_, after = voiceAfterMulti_;
    if (before >= 0) enqueueExclusiveVoice(before);
    else             enqueueMultiSelected();
    enqueueAction([this, before, after] {
        if (multiOp_ != MultiOp::reading) return;
        activeVoice_ = before;
        finishMultiOp({});
        if (after >= 0) selectVoice(after);
    });
    multiStepStart_ = now;
}

juce::String MidiEngine::loadMulti(const MultiSnapshot& s, int voiceAfter)
{
    if (!s.isValid())                  return "That multi is incomplete.";
    if (!midiOutputBackend_->isOpen()) return "Choose the synth's MIDI output in the MIDI pane first.";
    if (synthTypeIsMatrix12)           return "Multis are only supported on the Xpander for now.";
    if (readingVoice_ >= 0 || multiOp_ != MultiOp::idle) return "The synth is busy. Try again in a moment.";

    leaveMultiEdit(false);
    multiLive_   = false;
    activeVoice_ = -1;
    panelVoice_  = -1;
    followPanel_ = true;
    multiOp_     = MultiOp::loading;
    multiStep_   = 0;
    multiStepStart_ = juce::Time::getMillisecondCounter();
    sendAllNotesOff();

    const auto id   = (uint8_t)sysexID;
    const int  slot = Oberheim::kScratchpadProgram;

    // Settings first: recalling a multi also recalls stored patches into every voice, so the
    // real sounds have to follow it.
    enqueueMessage(s.settingsMessage(id, (uint8_t)slot), Oberheim::kPatchSendSettleMs);
    enqueueMultiSelected();
    enqueueAction([this, slot] { sendProgramChange(slot); }, Oberheim::kMultiLoadSettleMs);

    for (int v = 0; v < MultiSnapshot::kNumVoices; ++v)
    {
        enqueueAction([this, v] {
            multiStep_ = v + 1;
            multiStepStart_ = juce::Time::getMillisecondCounter();
            notifyMultiState(false, {});
        });
        enqueueExclusiveVoice(v);
        auto patch = s.voices[(size_t)v];
        patch[2] = id;
        patch[5] = (uint8_t)slot;
        enqueueMessage(std::move(patch), Oberheim::kPatchSendSettleMs);
        // With one voice selected a program change recalls the patch into that voice only.
        enqueueAction([this, slot] { sendProgramChange(slot); }, Oberheim::kVoiceLoadSettleMs);
    }
    enqueueAction([this, s, voiceAfter] {
        setCurrentMulti(s);
        multiLive_ = true;
        finishMultiOp({});
        selectVoice(voiceAfter);      // show it, read back from the synth
    });
    notifyMultiState(false, {});
    return {};
}

void MidiEngine::setMultiSetting(MultiSnapshot::Setting s, int voice, int value)
{
    if (!multiLive_ || multiOp_ != MultiOp::idle || readingVoice_ >= 0
        || voice < 0 || voice >= MultiSnapshot::kNumVoices) return;
    {
        const juce::ScopedLock sl(listenerLock);
        currentMulti_.set(s, voice, value);
    }
    multiPending_[(size_t)s][(size_t)voice] = true;
    multiEditTime_ = juce::Time::getMillisecondCounter();
}

void MidiEngine::sendPendingMultiEdits()
{
    const auto multi = getCurrentMulti();
    for (int s = 0; s < MultiSnapshot::kNumEditable; ++s)
        for (int v = 0; v < MultiSnapshot::kNumVoices; ++v)
        {
            auto& pending = multiPending_[(size_t)s][(size_t)v];
            if (!pending) continue;
            pending = false;
            if (!multiEditQueued_)
            {
                multiEditQueued_ = multiEditing_ = true;
                pageBeforeMultiEdit_ = currentRxPage;
                modeBeforeMultiEdit_ = juce::jmax(0, currentRxSubPage.load());
                enqueueMultiSelected();
            }
            const auto setting = (MultiSnapshot::Setting)s;
            enqueuePageSelectIfNeeded(MultiSnapshot::pageOf(setting), 0, Oberheim::kSliderPageSettleMs);
            const auto value = multi.settings[(size_t)(MultiSnapshot::indexOf(setting) + v)];
            enqueueMessage({ 0xF0, 0x10, (uint8_t)sysexID, 0x0A, 0x00, (uint8_t)(0x08 + v), 0x00, 0x00, 0x00,
                             (uint8_t)(value & 0x7F), (uint8_t)(value >> 7), 0xF7 }, Oberheim::kMultiEditGapMs);
        }
}

// Message thread, every timer tick. Only the latest value goes out, once the queue has room.
void MidiEngine::updateMultiEdit(juce::uint32 now)
{
    if (!sendScheduler_.isEmpty()) return;
    sendPendingMultiEdits();
    if (multiEditQueued_ && sendScheduler_.isEmpty()
        && (juce::int32)(now - multiEditTime_) > Oberheim::kMultiEditIdleMs)
        leaveMultiEdit();
}

// Anything that edits a sound calls this first: it must reach the voice, not the multi.
void MidiEngine::leaveMultiEdit(bool returnToVoice)
{
    sendPendingMultiEdits();
    if (!multiEditQueued_) return;
    multiEditQueued_ = false;
    if (const int voice = activeVoice_; returnToVoice && voice >= 0)
    {
        pressButton(0x04 << voice);     // from the multi, this selects that voice alone
        if (pageBeforeMultiEdit_ >= Matrix12::PAGE_VCO1 && pageBeforeMultiEdit_ < 0x60)
            enqueuePageSelectIfNeeded(pageBeforeMultiEdit_, modeBeforeMultiEdit_, Oberheim::kSliderPageSettleMs);
    }
    enqueueAction([this] { multiEditing_ = multiEditQueued_; });
}

void MidiEngine::finishMultiOp(const juce::String& error)
{
    multiOp_ = MultiOp::idle;
    notifyMultiState(true, error);
    notifyVoiceState(false);
}

void MidiEngine::notifyVoiceState(bool readFailed)
{
    const juce::ScopedLock sl(listenerLock);
    for (auto* l : listeners) l->onVoiceStateChanged(readFailed);
}

// Message thread, every timer tick.
void MidiEngine::updateVoiceState(juce::uint32 now)
{
    if (readingVoice_ >= 0)
    {
        if ((juce::int32)(now - voiceReadStart_) > voiceReadTimeoutMs_)
        {
            readingVoice_ = -1;
            notifyVoiceState(true);
        }
        return;
    }
    if (const int v = panelVoice_; v >= 0 && multiOp_ == MultiOp::idle
        && (juce::int32)(now - panelVoiceTime_.load()) >= Oberheim::kPanelVoiceDebounceMs)
    {
        panelVoice_ = -1;
        selectVoice(v);
    }
}

// Front-panel SINGLE / MULTI / Patch Edit buttons (cmd=0x0D). Bit 0 = SINGLE, bit 1 = MULTI,
// bits 2-7 = voices 1-6; several held together arrive OR'd.
void MidiEngine::handleProgrammerMode(const uint8_t* data, juce::String& logMsg)
{
    const int mask = (data[3] & 0x7F) | ((data[4] & 0x01) << 7);
    logMsg += " ProgrammerMode mask=0x" + juce::String::toHexString(mask);
    if (readingVoice_ >= 0 || multiOp_ != MultiOp::idle || multiEditing_) return;   // our own sequence is running

    if (mask & 0x01)      { followPanel_ = false; multiLive_ = false; }
    else if (mask & 0x02) followPanel_ = true;

    const int voices = mask >> 2;
    int voice = -1;
    if (voices != 0 && (voices & (voices - 1)) == 0)
        for (int i = 0; i < Oberheim::kNumVoices; ++i)
            if (voices == (1 << i)) voice = i;

    // One voice: follow it once the press has settled. Anything else (a chord, MULTI,
    // SINGLE) means no single voice is selected any more.
    panelVoiceTime_ = juce::Time::getMillisecondCounter();
    panelVoice_     = followPanel_ ? voice : -1;
    if (voice >= 0 && !followPanel_) return;
    if (voice < 0 && activeVoice_.exchange(-1) >= 0) notifyVoiceState(false);
}

void MidiEngine::storePatchToSlot(int slot)
{
    leaveMultiEdit();

    slot = juce::jlimit(0, 99, slot);

    std::vector<uint8_t> cache;
    {
        const juce::ScopedLock sl(listenerLock);
        cache = lastPatchSysexCache;
    }
    if (cache.size() != 399) return;

    // Dump the patch stamped to the target slot and activate it via program-change
    // (sendPatchBytesToSlot already does both, 150 ms apart).
    sendPatchBytesToSlot(cache, slot);

    // STORE commit: permanently writes the just-dumped patch into non-volatile patch
    // memory at this slot (F0 10 [id] 07 [slot] F7, 6 bytes total — verified against
    // XpanderController.StoreSinglePatchToSynth). This command byte does NOT collide
    // with mod-matrix SETSIGN, whose top-level command byte is 0x0F, not 0x07 — see
    // the G2 note in ROADMAP.md.
    juce::String logMsg = "TX: Store id=" + juce::String((int)sysexID)
                        + " prog=" + juce::String(slot);
    {
        const juce::ScopedLock sl(listenerLock);
        DBG(logMsg);
        for (auto* l : listeners) l->onStatusUpdate(logMsg);
    }
    enqueueMessage({0xF0, 0x10, (uint8_t)sysexID, 0x07, (uint8_t)slot, 0xF7},
                   Oberheim::kPatchSendSettleMs);

    // Re-request the slot to confirm the store landed.
    enqueueAction([this, slot] { requestPatchDump(slot); }, 0);
}

void MidiEngine::handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message) {
    // Drop real-time system messages: they arrive at very high frequency (MIDI clock
    // at 48/sec at 120 BPM, active sensing every 300ms) and would flood the message
    // thread with callAsync calls, making the UI unresponsive and keeping the LED lit.
    if (message.isActiveSense() || message.isMidiClock() ||
        message.isMidiStart() || message.isMidiStop() || message.isMidiContinue())
        return;

    // Snapshot the designated synth input under the lock once per message — it can be
    // reassigned from the message thread (setSynthInput) while we run on the MIDI thread.
    juce::String synthIn;
    {
        const juce::ScopedLock sl(listenerLock);
        synthIn = synthInputName;
        for (auto* l : listeners) l->onMidiActivity(true);
    }

    // CC automation: intercept mapped CC from controller/DAW inputs before MIDI thru.
    // Deferred to the message thread via pushHostControllerValue -- this runs on the MIDI
    // thread, and applyCcMapping's actual synth send touches sendScheduler_, which is
    // message-thread-only with no lock (MidiSendQueue.h). Calling it synchronously here
    // raced the message thread's own queue drain (found 2026-09-21: reached a real
    // Matrix-12 corrupted and locked it up, recovered only by power-cycling the unit).
    // Only a thread-safe lookup (getCcMap, lock-guarded) plus an atomic push happen here;
    // applyCcMapping itself only ever runs from timerCallback now, same as the host-
    // plugin-buffer path already did.
    if (message.isController())
    {
        bool fromSynth = (source != nullptr && source->getName() == synthIn
                          && synthIn.isNotEmpty());
        int cc = message.getControllerNumber();
        if (!fromSynth && getCcMap(cc) >= 0)
        {
            pushHostControllerValue(cc, message.getControllerValue());
            return;
        }
    }

    // MIDI thru: forward non-SysEx from controller inputs (not the synth input) to the output.
    // Only active when a synth input is explicitly designated — safe default is no forwarding.
    if (!message.isSysEx() && synthIn.isNotEmpty())
    {
        bool fromSynth = (source != nullptr && source->getName() == synthIn);
        if (!fromSynth)
        {
            // Lock: setMidiOutput (message thread) may reset midiOutputBackend_ concurrently.
            const juce::ScopedLock sl(listenerLock);
            if (midiOutputBackend_->isOpen())
                midiOutputBackend_->send(message);
        }
    }

    juce::String logMsg = "RX: ";
    if (message.isSysEx()) {
        auto data = message.getSysExData();   // F0 excluded, F7 excluded
        int  len  = message.getSysExDataSize();
        logMsg += "SysEx [" + juce::String(len) + "] ";
        for (int i = 0; i < juce::jmin(len, 16); ++i)
            logMsg += juce::String::toHexString(data[i]) + " ";
        if (len > 16) logMsg += "...";

        if (len >= 3 && data[0] == 0x10) {
            // Auto-designate the first port that sends valid Oberheim SysEx as the synth input
            // (persisted routing setting — which port to treat as "the synth" for thru/CC gating).
            bool justDesignatedPort = false;
            if (synthIn.isEmpty() && source != nullptr)
            {
                synthIn = source->getName();
                const juce::ScopedLock sl(listenerLock);
                synthInputName = synthIn;
                justDesignatedPort = true;
            }

            // Live, non-persisted "seen this session" confirmation — separate from the
            // routing name above, which can be restored from a *previous* session's
            // settings even while the synth is powered off right now. Fires once per
            // session, the first time we actually see a real Oberheim message, so the
            // SYNTH LED reflects a live sighting instead of stale routing config.
            bool justConfirmedLive = false;
            {
                const juce::ScopedLock sl(listenerLock);
                if (!synthSeenThisSession) { synthSeenThisSession = true; justConfirmedLive = true; }
            }

            if (justDesignatedPort || justConfirmedLive)
            {
                const juce::ScopedLock sl(listenerLock);
                for (auto* l : listeners) l->onSynthInputDetected(synthIn);
            }

            // Auto-learn the hardware's configured device ID from the first Oberheim
            // SysEx we receive. The receive path doesn't filter by ID (so IN still works
            // when it's wrong), but outgoing SysEx embeds sysexID and is silently ignored
            // by the hardware unless it matches.
            int detectedId = (int)data[1];
            if (detectedId >= 0 && detectedId < 16 && detectedId != sysexID)
            {
                sysexID = detectedId;
                const juce::ScopedLock sl(listenerLock);
                for (auto* l : listeners) l->onSysexIDDetected(detectedId);
            }

            uint8_t cmd = data[2];
            if      (cmd == 0x0B && len >= 5)  handlePageSelect     (data,      logMsg);
            else if (cmd == 0x0A && len >= 10) handleParameterChange(data, len, logMsg);
            else if (cmd == 0x01)              handlePatchDump      (data, len, logMsg);
            else if (cmd == 0x0F)              handleModRouting     (data, len, logMsg);
            else if (cmd == 0x0E && len >= 4)  handleProgramNav     (data,      logMsg);
            else if (cmd == 0x0D && len >= 5)  handleProgrammerMode (data,      logMsg);
        }
    } else if (message.isProgramChange()) {
        int progNum = message.getProgramChangeNumber();
        logMsg += "ProgramChange prog=" + juce::String(progNum);
        // Absolute ground truth from the synth — always reset currentProgram and
        // notify listeners. Two dump requests for the same program (if both 0x0E
        // SysEx and a MIDI PC arrive for the same patch change) are harmless.
        // Matches XpanderController.MIDIEvents.cs synth-input PC handler.
        if (progNum >= 0 && progNum < 100) {
            currentProgram = progNum;
            const juce::ScopedLock sl(listenerLock);
            for (auto* l : listeners) l->onProgramChangeReceived(progNum);
        }
    } else {
        // Channel messages (note-on/off, CC, pitch bend, aftertouch) arrive at high
        // frequency when playing a controller and are not diagnostically useful.
        // Skip logging them to avoid flooding the message thread with callAsync work.
        return;
    }

    DBG(logMsg);

    {
        const juce::ScopedLock sl(listenerLock);
        for (auto* l : listeners) l->onStatusUpdate(logMsg);
    }
}
