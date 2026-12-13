# How the pieces fit together

[Back to JarvisNano](../README.md) · [Adaptive voice](ADAPTIVE_VOICE.md) · [Hardware](HARDWARE.md)

## 1. System & Companion Topology

```mermaid
flowchart LR
    Human["Human (Voice · Touch · Buttons · Motion)"]

    subgraph Device["ESP32-S3-Touch-AMOLED-1.75C (ESP-IDF 5.5.6)"]
        Sensors["HAL · ES7210/ES8311 · QMI8658C · CST9217 · AXP2101"]
        Core["jr_core (Session · Timers · Notes · Desk Modes · Rest Ladder)"]
        Wake["jr_wake (WakeNet9 'Jarvis' Task)"]
        Transport["jr_transport (Gemini Live WSS)"]
        Tools["Tools (25 local + optional second opinion + 6 gateway)"]
        Glass["jr_display (Glass 3.7 · 10 Dials · Cortex · Codex Cards · 60 Hz TE)"]
        HTTP["HTTP Control Plane + Embedded Command Deck & Diag Lab"]
    end

    Gemini["Google Gemini Live"]
    MCP["JarvisMCP Gateway"]
    Deck["Browser Command Deck / jarvisctl CLI"]
    ZeroChat["Paired ZeroChat Phone (Private Wi-Fi)"]

    Human --> Sensors --> Core
    Sensors --> Wake --> Core
    Core <--> Transport <--> Gemini
    Core <--> Tools <--> MCP
    Tools <-->|"Optional MEDIUM"| Gemini
    Core --> Glass --> Human
    Sensors --> Glass
    Deck <-->|"Command Deck · Codex · Canvas · OTA"| HTTP
    ZeroChat <-->|"Leased 16 kHz Mic / 24 kHz Speaker PCM"| HTTP
    HTTP --> Core
    HTTP --> Glass
```

## 2. Voice Turn & Tool Routing

```mermaid
sequenceDiagram
    participant U as User
    participant A as Audio + jr_wake
    participant C as jr_core
    participant G as Gemini Live
    participant L as Local tools
    participant M as JarvisMCP (Keep-Alive)
    participant D as Speaker + Talk

    U->>A: Speak or say "Jarvis"
    A->>A: 24->16 kHz AEC + WakeNet9 detect
    A->>G: 16 kHz PCM realtimeInput
    G-->>C: Server VAD + function call
    alt Local tool (25 built-in)
        C->>L: Execute on-device (timer/desk/note/care/glass/expression/status)
        L-->>C: Local JSON result
    else Second opinion requested and budget available
        C->>G: Standalone text over separate MEDIUM connection
        G-->>C: Output transcription + IDLE
    else Gateway tool (6 MCP)
        C->>M: Persistent HTTPS keep-alive + allowlist
        M-->>C: Bounded <=3 KB projected result
    end
    C->>G: functionResponse
    G-->>D: 24 kHz PCM -> Adaptive Jitter Buffer
    D->>U: ES8311 audio + playback-driven smile
```

A [guided tour](PROTOCOL.md#voice-navigation) advances one step per user turn. [Talk](TOUR.md#talk-mode) fills the screen during the conversation and returns to the lesson afterward. An accepted [voice reaction](PROTOCOL.md#voice-expressions) changes the character’s expression for five seconds without adding a sound.

## 3. Adaptive Power & Deep-Sleep Ladder

```mermaid
flowchart LR
    Awake["AWAKE<br/>240 MHz · 24 fps · 125 Hz IMU<br/>Live Voice / HTTP Burst"]
    Ambient["AMBIENT<br/>20 s still · 160 MHz · Dimmed<br/>Wi-Fi Min-Modem"]
    Whisper["WHISPER<br/>5 min still · 80 MHz Muted Rest<br/>0-fps Still Clock / 2 fps · 21 Hz IMU"]
    Dream["DREAM / NIGHTSTAND<br/>15 min still or Face-Down<br/>80 MHz · Wi-Fi Max-Modem · Quiet Clock"]
    Sleep["DEEP SLEEP<br/>+10 min on Battery · Panel Off<br/>RTC Timers & Activity Persisted"]
    Wake["WAKE SOURCES<br/>QMI8658 WoM Lift (GPIO21)<br/>CST9217 Touch (GPIO11)<br/>RTC Timer / Alarm Expiry"]

    Awake -->|"20 s still"| Ambient
    Ambient -->|"5 min still"| Whisper
    Whisper -->|"15 min still"| Dream
    Awake -->|"Face-down"| Dream
    Dream -->|"10 min on battery<br/>(no OTA / lease)"| Sleep
    Sleep --> Wake
    Wake -->|"Restores RTC state"| Awake
```

> Below 20% battery off USB, the rest ladder runs **4× faster** and brightness caps to `45%` (`14%` whisper). On USB with **Desk Battery-Care** enabled, AXP2101 caps CV to `4.0 V` and holds at `80%` on VBUS Power-Path. Deep sleep is refused during OTA probation, active companion leases, or USB power.
