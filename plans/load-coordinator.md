# Load coordinator follow-ups

Status: tuning and calendar integration remain. See [market server](../docs/market-server.md) for ingest behavior.

- Replace the newest-bar tolerance in Planner with the last completed session from the [market calendars](calendars.md). Test weekends, holidays, short sessions and holes inside a daily queue. Keep recorded empty spans so a restart does not repeat unfillable requests.
- Measure request rates and tier ceilings with visible, watched and background demand competing. Verify that a slow source cannot block unrelated adapters. Use the fake clock and scripted adapters to reproduce failures before changing defaults.

## Polls and backfills

Check refusal back-off across all polls of a source while keeping independent poll periods. Verify progress through a full server history sweep under foreground demand.

## Realtime, and streams

Measure silence thresholds and channel caps per adapter. Verify polling fallback and gap repair after reconnect with both list and instrument subscriptions.
