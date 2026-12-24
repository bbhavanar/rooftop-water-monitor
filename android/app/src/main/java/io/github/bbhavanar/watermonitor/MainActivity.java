package io.github.bbhavanar.watermonitor;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.view.KeyEvent;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;

/* The Water Monitor app: opens the live dashboard full screen.
   The dashboard itself lives on the website, so every update there
   reaches the app at once - this app never needs reinstalling. */
public class MainActivity extends Activity {
    static final String HOME = "https://bbhavanar.github.io/rooftop-water-monitor/";
    static final String HOST = "bbhavanar.github.io";
    WebView web;

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        web = new WebView(this);
        setContentView(web);
        WebSettings s = web.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);            // the page remembers its settings and setup key
        s.setDatabaseEnabled(true);
        s.setMediaPlaybackRequiresUserGesture(false);
        s.setCacheMode(WebSettings.LOAD_DEFAULT);
        s.setUserAgentString(s.getUserAgentString() + " WaterMonitorApp/1.0");   // the page hides its Install button inside the app
        web.setWebViewClient(new WebViewClient() {
            @Override
            public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest r) {
                Uri u = r.getUrl();
                if (HOST.equals(u.getHost())) return false;          // our own pages stay in the app
                try { startActivity(new Intent(Intent.ACTION_VIEW, u)); } catch (Exception e) { }
                return true;                                          // other links open in the browser
            }
            @Override
            public void onReceivedError(WebView v, WebResourceRequest r, WebResourceError e) {
                if (r.isForMainFrame()) v.loadDataWithBaseURL(HOME,
                    "<html><body style='margin:0;font-family:sans-serif;background:#08121c;color:#e8f0f7;display:flex;align-items:center;justify-content:center;height:100vh;text-align:center'>"
                  + "<div><div style='font-size:22px;font-weight:600;margin-bottom:8px'>No internet</div>"
                  + "<div style='opacity:.75;margin-bottom:22px'>Connect to WiFi or mobile data.</div>"
                  + "<button onclick=\"location.href='" + HOME + "'\" style='border:0;border-radius:999px;padding:12px 26px;font-size:16px;background:#1565d8;color:#fff'>Try again</button></div></body></html>",
                    "text/html", "utf-8", null);
            }
        });
        if (saved != null) web.restoreState(saved); else web.loadUrl(HOME);
    }

    @Override protected void onSaveInstanceState(Bundle out) { super.onSaveInstanceState(out); web.saveState(out); }

    @Override
    public boolean onKeyDown(int code, KeyEvent ev) {
        if (code == KeyEvent.KEYCODE_BACK && web.canGoBack()) { web.goBack(); return true; }
        return super.onKeyDown(code, ev);
    }
}
