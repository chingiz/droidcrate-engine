package dce.cpp;

import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;

/** An app with C++ code (count.cpp), for lldb and for crash reports: scripts/test-lldb.sh. */
public class Main extends Activity {
    static { System.loadLibrary("count"); }
    static native int count(int by);
    static native void crash();
    private int rounds;

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        TextView text = new TextView(this);
        text.setTextSize(40);
        setContentView(text);
        text.post(new Runnable() {
            @Override public void run() {
                text.setText("count " + count(2));
                android.util.Log.i("Count", text.getText().toString());
                rounds++;
                if (getIntent().hasExtra("crash") && rounds == 5) crash();
                text.postDelayed(this, 200);
            }
        });
        for (int i = 0; i < 4; i++) new Thread(() -> { for (;;) byte_array(); }, "garbage " + i).start();
    }
    static volatile byte[] garbage;
    static void byte_array() { garbage = new byte[100000]; try { Thread.sleep(1); } catch (InterruptedException e) { } }
}
