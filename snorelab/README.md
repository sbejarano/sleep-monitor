# Snore lab

Teaches the system what **your** snoring sounds like, instead of the simple built-in rule
(which also counts doors, traffic and other low-pitched sounds).

## How it works
1. **Collect.** The mic board (firmware/mics_single) keeps the last 3 s of sound in memory (8 kHz). After each
   sound event it sends the Pi a fingerprint (32 frequency bands x 186 steps of 16 ms) and, while collecting is on,
   the 3 s of audio. Sounds heard while the radar saw nobody in bed are labeled "other" automatically and their
   audio is not kept (max 20 per hour are sent).
2. **Label.** Open **http://10.0.0.127:8090** (phone or laptop). Listen and tap Snore / Breathing / Other.
   The audio file is deleted as soon as you label it. Unlabeled clips are deleted after 7 days.
   Aim for ~200 snores and as many other sounds. A few nights is enough.
3. **Train.** Tap "Train model" (needs 20+ of each to start; better with more). It reports, on clips it did not
   train on, how many snores it catches and how many of its "snore" calls are right. Retrain any time.
4. **Run.** From then on, every in-bed sound is scored and published on `sleep/bedroom/snoreml/snore`
   (`snore` 0/1, `prob`, `peak_db`). Grafana shows them as red dots / "Snores (your model)", and the morning
   review prefers them over the rule's count. Turn collecting off on the page when you're done labeling: the board
   then sends fingerprints only (no audio) and only for in-bed sounds.

## Install / update on the Pi
```
cd ~/sleep-monitor
docker compose up -d --build snorelab
```
Data lives in `./snorelab-data` (database, unlabeled clips, model). Delete that folder to start over.

## Settings (docker-compose environment, optional)
- `SNORE_THRESHOLD` (default 0.5): raise it (e.g. 0.7) if the model calls too many non-snores a snore.
- `KEEP_UNLABELED_DAYS` (default 7).
