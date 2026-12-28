package dev.nxnative.android;

import static dev.nxnative.android.SecondScreenPolicy.*;

public final class SecondScreenPolicyJvmTest {
    public static void main(String[] args) {
        assert parse("") == OFF && parse("0") == OFF && parse("4") == OFF;
        assert parse("1") == BUILT_IN && parse("2") == ANY && parse("3") == AUTO;
        for (boolean game : new boolean[]{true, false}) {
            for (boolean other : new boolean[]{true, false}) {
                assert !eligible(OFF, game, other);
                assert eligible(ANY, game, other);
                assert eligible(BUILT_IN, game, other) == (game && other);
                assert eligible(AUTO, game, other) == (game && other);
            }
        }
        assert parse(null) == OFF;
        assert stalledMicros(null) == -1;
        assert stalledMicros("full avg10=1.0 total=300") == -1;
        assert stalledMicros("some avg10=0.0") == -1;
        assert stalledMicros("some total=invalid") == -1;
        assert stalledMicros("some avg10=0.32 avg60=1.23 avg300=0.83 total=6603945") == 6603945L;
        Stalls stalls = new Stalls();
        assert !stalls.update(1000, 9_000_000L);  // ignore pressure before the game started
        assert !stalls.update(1200, 9_019_999L);
        assert stalls.update(1400, 9_039_999L);  // 20 ms stalled over 200 ms
        assert !stalls.update(1900, 9_060_000L); // delayed sample, below 10%
        assert !stalls.update(2100, 100L);       // counter reset
        assert !stalls.update(2300, -1L);        // device does not expose PSI
        assert !stalls.update(2500, 7_000_000L);
        assert stalls.update(2700, 7_080_000L);
        long threshold = 512L << 20;
        assert !pressure(false, 2 * threshold + 1, threshold);
        assert pressure(false, 2 * threshold, threshold);
        assert pressure(false, threshold, threshold);
        assert !pressure(false, 0, 0);
        assert pressure(true, 3 * threshold, threshold);
    }
}
