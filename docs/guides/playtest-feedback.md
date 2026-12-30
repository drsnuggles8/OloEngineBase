# KESTREL playtest feedback

Open **Feedback (F8)** from the Windows playtest launcher or press **F8** in the game. Choose
a category and describe what you tried, expected and experienced. The form shows the build ID
and content fingerprint that travel with your report.

Open an attachment and select **Prepare preview** to inspect what it contains. Select
**Include this attachment** for each item you want to send. **Allow included technical
diagnostics** is a separate choice for the log, save, command trace and performance report.
Turning that choice off clears those previews and selections.

| Attachment | What the preview shows |
|---|---|
| Screenshot | The image of the foreground game window while the reporter briefly hides, reduced to at most 800 pixels wide. |
| Recent game log | The actual text of up to 24 KiB of the current log. It says what was done in the game, with the names the player gave. |
| Local save | The most recent local save's filename, display name, scene, entity count and format. The complete file includes resort state and player-entered names. |
| Command trace | The latest JSON file in `%LOCALAPPDATA%/KESTREL/PlaytestTraces`, with its starting state kind, command sample and final checkpoint. Copy a compatible file from the [recording tools](command-traces.md#recording-and-replaying) into that folder. The complete trace can contain a starting save and recorded commands. |
| Performance report | The complete most recent session or benchmark report in `%LOCALAPPDATA%/KESTREL/PlaytestReports`, including hardware and frame-time details. |

The client saves the report and its selected attachments in
`%LOCALAPPDATA%/KESTREL/FeedbackQueue` before attempting delivery. A confirmed receipt removes
the local copy. Connection failures and rate limits leave the report queued. The form explains the
result and offers **Retry a queued report** and **Delete a queued report**. If the receipt is
confirmed and the local copy cannot be removed, the form confirms delivery with a warning and
the local copy still includes its attachments.

Retrying preserves the report ID and attachment bytes. If the receiver rejects a new submission,
the form keeps its draft open so you can edit it and send it again. If the receiver rejects a
queued report on retry, you can delete the queued copy and start a fresh draft. The local queue
holds up to 16 reports.

## Run a synthetic fixture

The receiver uses Python's standard-library TLS, HTTP and SQLite support. Python is already
available to the repository's scripts and CI. The fixture runs on Windows (Python 3.13 or later)
and Linux. OpenSSL's command-line tool creates a one-day local certificate for tests. On Windows
the fixture can use Git for Windows' bundled OpenSSL.

Run the standalone service tests from the repository root.

```powershell
python -m unittest discover -s tools/feedback_service -v
```

With the Windows KESTREL module built, run the native client, private receipt and replay check.

```powershell
python tools/feedback_service/test_kestrel_e2e.py `
  --tests build-cached/GameModule/KestrelProject/Release/Kestrel-Tests.exe `
  --server bin/Release/OloServer/OloServer.exe `
  --output build-cached/kestrel-feedback
```

For an interactive package check, call `fixture_certificate()` from
`tools/feedback_service/fixture.py` with a private temporary directory. Start
`python tools/feedback_service/server.py --cert <fixture.pem> --key <fixture-key.pem> --storage <private-directory>`.
The process prints an HTTPS origin on `127.0.0.1`. Set `KESTREL_FEEDBACK_ORIGIN` to that numeric loopback origin
and `KESTREL_FEEDBACK_FIXTURE_CA` to the certificate path before launching the package. The latter
is valid only for IPv4 loopback. Use a disposable user-data directory for these runs and synthetic
text and attachments. Shut down the fixture and remove the temporary submissions and TLS files
after verification.

## Receiver contract

`POST /v1/reports` accepts a UTF-8 JSON version 1 document with a client-generated ID, category,
text, build ID, content fingerprint, diagnostic consent and optional individually consented
attachments. Each attachment has a known kind and base64 data. The receiver limits the request to
24 MiB, decoded attachments to 16 MiB combined, and fixture traffic to eight attempts per minute.
Per-attachment limits are 4 MiB for PNG, 128 KiB for log, 12 MiB each for save and trace, and
64 KiB for the performance report.

The receiver checks framing and attachment envelopes. It exposes a single submission route.
SQLite stores accepted bodies as untrusted bytes under a private directory. Reviewers extract
and replay attachments in an isolated local environment. A repeat with the same ID and exact
bytes receives the original acknowledgment.

Use an owner-only directory outside the checkout for TLS keys and storage. The receiver checks the
Windows ACLs of the storage directory and existing database files at startup. On Linux it checks
the storage directory's owner-only permissions. Requests and attachments are excluded from HTTP logs.
Production deployment, retention, access, and privacy review remain in
[#1847](https://github.com/drsnuggles8/OloEngineBase/issues/1847). Share sanitized findings only.
