package org.wsa.probe.webview;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.view.ViewGroup;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;
import android.widget.TextView;

public final class MainActivity extends Activity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        WebView webView = new WebView(this);
        TextView releaseMarker = new TextView(this);
        int padding = (int) (16 * getResources().getDisplayMetrics().density);
        releaseMarker.setPadding(padding, padding / 2, padding, padding / 2);
        releaseMarker.setText("D1_WEBVIEW_PASS");
        releaseMarker.setTextColor(Color.WHITE);
        releaseMarker.setBackgroundColor(Color.rgb(123, 31, 162));
        releaseMarker.setVisibility(TextView.GONE);
        webView.setWebViewClient(
                new WebViewClient() {
                    @Override
                    public void onPageFinished(WebView view, String url) {
                        view.evaluateJavascript(
                                "document.querySelector('#status').textContent.startsWith('webview-ok')",
                                result -> {
                                    if ("true".equals(result)) {
                                        view.postDelayed(
                                                () -> {
                                                    releaseMarker.setVisibility(TextView.VISIBLE);
                                                    releaseMarker.invalidate();
                                                },
                                                9000);
                                    }
                                });
                    }
                });
        webView.getSettings().setJavaScriptEnabled(true);
        webView.loadUrl("file:///android_asset/probe.html");
        FrameLayout frame = new FrameLayout(this);
        frame.addView(
                webView,
                new FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.MATCH_PARENT));
        frame.addView(
                releaseMarker,
                new FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));
        setContentView(frame);
    }
}
