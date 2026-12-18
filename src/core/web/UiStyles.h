// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string_view>

// Shared stylesheet for every server-rendered page. CSP forbids external
// stylesheets and style attributes, so all pages embed this nonce-authorized
// block once. StatusRenderer includes the marker comment and is skipped by
// WebServer::send_html's automatic injection.
inline constexpr std::string_view kUiStylesMarker = "/* pinghq-ui-styles */";

inline constexpr std::string_view kSharedStyles = R"CSS(
/* pinghq-ui-styles */
:root {
  --bg: #f7f8fa;
  --surface: #ffffff;
  --surface-muted: #f9fafb;
  --surface-strong: #eaecf0;
  --sidebar-bg: #f4f6f8;
  --border: #e5e7eb;
  --border-strong: #d0d5dd;
  --text: #172033;
  --text-muted: #475467;
  --text-subtle: #667085;
  --text-placeholder: #98a2b3;
  --accent: #0f766e;
  --accent-hover: #115e59;
  --accent-soft: #ddf4ee;
  --accent-border: #a7f3d0;
  --focus-ring: #ccfbf1;
  --success: #067647;
  --success-bg: #ecfdf3;
  --success-border: #abefc6;
  --warning: #b54708;
  --warning-bg: #fffaeb;
  --warning-border: #fedf89;
  --danger: #b42318;
  --danger-bg: #fef3f2;
  --danger-border: #fecdca;
  --info: #175cd3;
  --info-bg: #eff8ff;
  --info-border: #b2ddff;
  --radius: 12px;
  --radius-sm: 8px;
  --shadow: 0 1px 3px rgba(16, 24, 40, 0.06);
  --font-sans: system-ui, -apple-system, "Segoe UI", Roboto, "Helvetica Neue", Arial, sans-serif;
  --font-mono: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, "Liberation Mono", monospace;
}
*, *::before, *::after { box-sizing: border-box; }
html { -webkit-text-size-adjust: 100%; }
body {
  margin: 0;
  font-family: var(--font-sans);
  font-size: 15px;
  line-height: 1.55;
  color: var(--text);
  background: var(--bg);
  -webkit-font-smoothing: antialiased;
}
h1, h2, h3, p { margin-top: 0; }
h1 { font-size: 28px; line-height: 1.2; letter-spacing: -0.02em; font-weight: 700; margin-bottom: 8px; }
h2 { font-size: 17px; line-height: 1.3; letter-spacing: -0.01em; font-weight: 650; margin-bottom: 12px; }
h3 { font-size: 15px; line-height: 1.35; font-weight: 650; margin-bottom: 8px; }
a { color: var(--accent); text-decoration: none; }
a:hover { text-decoration: underline; }
code { font-family: var(--font-mono); font-size: 0.9em; }
:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
.skip-link {
  position: absolute; left: 12px; top: -100px; z-index: 100;
  background: var(--text); color: #fff; padding: 8px 12px; border-radius: 6px;
}
.skip-link:focus { top: 12px; }
.mono { font-family: var(--font-mono); font-size: 13px; }
.muted { color: var(--text-muted); }
.subtle { color: var(--text-subtle); }
.mb-10 { margin-bottom: 10px; }
.error { color: var(--danger); }

/* App shell */
.app-shell { display: grid; grid-template-columns: 248px minmax(0, 1fr); min-height: 100vh; }
.sidebar {
  background: var(--sidebar-bg); color: var(--text-muted); padding: 20px 14px;
  border-right: 1px solid var(--border);
  display: flex; flex-direction: column; gap: 14px;
  position: sticky; top: 0; height: 100vh; overflow-y: auto;
}
.brand { display: inline-flex; align-items: center; gap: 10px; color: var(--text); font-weight: 700; font-size: 16px; letter-spacing: -0.01em; }
.brand:hover { text-decoration: none; }
.brand-mark {
  display: inline-flex; align-items: center; justify-content: center;
  width: 32px; height: 32px; border-radius: 9px; flex: none;
  background: linear-gradient(135deg, #14b8a6, #0f766e);
  color: #fff; box-shadow: inset 0 0 0 1px rgba(255, 255, 255, 0.18);
}
.brand-mark svg { width: 18px; height: 18px; display: block; }
.sidebar .brand { padding: 2px 8px 0; }
.sidebar-top { display: flex; align-items: center; justify-content: space-between; gap: 10px; }
.sidebar-nav { display: flex; flex-direction: column; gap: 14px; flex: 1; min-height: 0; }
.nav-toggle { display: none; }
.nav-group { display: grid; gap: 2px; }
.nav-group-label {
  font-size: 10px; font-weight: 700; letter-spacing: 0.09em; text-transform: uppercase;
  color: var(--text-muted); padding: 4px 10px 6px;
}
.nav-link {
  display: flex; align-items: center; gap: 9px; padding: 8px 10px; border-radius: 8px;
  color: var(--text-muted); font-size: 13.5px; font-weight: 500; line-height: 1.35;
}
.nav-link:hover { background: var(--surface-strong); color: var(--text); text-decoration: none; }
.nav-link[aria-current="page"] { background: var(--accent-soft); color: var(--accent); font-weight: 650; }
.sidebar-footer {
  margin-top: auto; padding: 14px 8px 2px; border-top: 1px solid var(--border);
  display: grid; gap: 8px;
}
.sidebar-footer .button { width: 100%; justify-content: center; color: var(--text-muted); border-color: var(--border-strong); background: var(--surface); }
.sidebar-footer .button:hover { background: var(--surface-muted); color: var(--text); }
.sidebar-footer .nav-link { padding-left: 2px; }
.app-main { min-width: 0; padding: 30px 40px 64px; }
.page-header { display: flex; align-items: flex-start; justify-content: space-between; gap: 20px; flex-wrap: wrap; margin-bottom: 24px; }
.page-header h1 { margin-bottom: 4px; }
.eyebrow { font-size: 11px; font-weight: 700; letter-spacing: 0.08em; text-transform: uppercase; color: var(--accent); margin-bottom: 5px; }
.page-subtitle { color: var(--text-muted); font-size: 14px; max-width: 68ch; margin: 0; }
.page-actions { display: flex; align-items: center; gap: 9px; flex-wrap: wrap; }
.back-link { display: inline-flex; align-items: center; gap: 5px; font-size: 13px; font-weight: 650; color: var(--text-muted); margin-bottom: 10px; }
.back-link:hover { color: var(--accent); text-decoration: none; }
.section-stack { display: grid; gap: 20px; }
.content { max-width: 1180px; }

/* Panels and grids */
.panel { background: var(--surface); border: 1px solid var(--border); border-radius: var(--radius); box-shadow: var(--shadow); overflow: hidden; }
.panel-header { padding: 14px 20px; border-bottom: 1px solid var(--border); display: flex; align-items: center; justify-content: space-between; gap: 12px; flex-wrap: wrap; }
.panel-header h2, .panel-title { font-size: 14px; font-weight: 650; margin: 0; }
.panel-subtitle { font-size: 12px; color: var(--text-subtle); margin: 0; }
.panel-body { padding: 20px; }
.panel-body-flush { padding: 0; }
.grid-2 { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 16px; }
.stat-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(180px, 1fr)); gap: 12px; }
.stat-card { background: var(--surface); border: 1px solid var(--border); border-radius: var(--radius); padding: 16px 18px; box-shadow: var(--shadow); }
.stat-label { display: block; font-size: 11px; font-weight: 700; letter-spacing: 0.05em; text-transform: uppercase; color: var(--text-subtle); margin-bottom: 4px; }
.stat-value { display: block; font-size: 24px; font-weight: 700; line-height: 1.2; letter-spacing: -0.02em; }
.stat-meta { display: block; font-size: 12px; color: var(--text-subtle); margin-top: 3px; }

/* Buttons and links */
button, .button {
  display: inline-flex; align-items: center; justify-content: center; gap: 6px;
  min-height: 36px; padding: 8px 14px; border-radius: var(--radius-sm);
  border: 1px solid var(--border-strong); background: var(--surface); color: var(--text);
  font-family: inherit; font-size: 13px; font-weight: 650; line-height: 1.2;
  cursor: pointer; text-decoration: none; white-space: nowrap;
}
button:hover, .button:hover { background: var(--surface-muted); text-decoration: none; }
.button-primary { background: var(--accent); border-color: var(--accent); color: #fff; }
.button-primary:hover { background: var(--accent-hover); border-color: var(--accent-hover); }
.button-ghost { border-color: var(--border-strong); background: var(--surface); color: var(--text-muted); }
.button-ghost:hover { background: var(--surface-muted); border-color: #98a2b3; color: var(--text); }
.button-danger { color: var(--danger); border-color: var(--danger-border); background: var(--surface); }
.button-danger:hover { background: var(--danger-bg); }
.button-sm { min-height: 30px; padding: 5px 10px; font-size: 12px; }
.button-full { width: 100%; }
.button-link { color: var(--accent); font-weight: 650; }
.inline-form { display: inline-flex; align-items: center; gap: 6px; margin: 0; }
.action-row { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.action-row-end { justify-content: flex-end; }
.action-divider { width: 1px; height: 20px; background: var(--border); display: inline-block; flex: none; }

/* Forms */
.field { display: flex; flex-direction: column; gap: 6px; min-width: 0; }
.form-grid { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 18px 20px; }
.field-full { grid-column: 1 / -1; }
.field label, .field-label { font-size: 13px; font-weight: 650; color: var(--text); }
.field-hint, small { font-size: 12px; color: var(--text-subtle); }
.field-hint { margin: 0; }
input[type="text"], input[type="password"], input[type="number"], input[type="email"], input[type="url"], select, textarea {
  width: 100%; min-height: 38px; padding: 8px 11px; border-radius: 8px;
  border: 1px solid var(--border-strong); background: var(--surface); color: var(--text);
  font-family: inherit; font-size: 14px; line-height: 1.35;
  box-shadow: 0 1px 2px rgba(16, 24, 40, 0.04);
}
select { padding-right: 30px; }
input::placeholder, textarea::placeholder { color: var(--text-placeholder); opacity: 1; }
input:hover, select:hover, textarea:hover { border-color: #98a2b3; }
input:focus, select:focus, textarea:focus { outline: none; border-color: var(--accent); box-shadow: 0 0 0 3px var(--focus-ring); }
input[readonly], input:disabled, select:disabled { background: var(--surface-muted); color: var(--text-muted); }
input[type="checkbox"] { width: 16px; height: 16px; min-height: 0; accent-color: var(--accent); margin: 0; flex: none; }
.check-stack { display: grid; gap: 10px; }
.check-row { display: flex; align-items: flex-start; gap: 9px; font-size: 14px; font-weight: 500; color: var(--text); cursor: pointer; }
.check-row input { margin-top: 3px; }
.check-row strong { display: block; font-weight: 650; }
.check-row .field-hint { display: block; margin-top: 1px; font-weight: 400; }
.fieldset { border: 1px solid var(--border); border-radius: var(--radius); padding: 18px 20px 20px; margin: 0; }
.fieldset + .fieldset { margin-top: 16px; }
.fieldset legend { padding: 0 6px; font-size: 14px; font-weight: 650; color: var(--text); }
.fieldset legend .badge { margin-left: 7px; vertical-align: 1px; }
.fieldset.is-inactive .form-grid > :not(:first-child) { opacity: 0.55; }
.fieldset.is-inactive .form-grid > :not(:first-child) input,
.fieldset.is-inactive .form-grid > :not(:first-child) select { background: var(--surface-muted); }
.form-actions { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; margin-top: 22px; padding-top: 18px; border-top: 1px solid var(--border); }

/* Alerts and notices */
.alert { display: flex; align-items: flex-start; gap: 10px; padding: 12px 14px; border: 1px solid; border-radius: var(--radius-sm); font-size: 14px; margin-bottom: 16px; }
.alert strong { font-weight: 650; }
.alert-error { background: var(--danger-bg); border-color: var(--danger-border); color: var(--danger); }
.alert-success { background: var(--success-bg); border-color: var(--success-border); color: var(--success); }
.alert-warning { background: var(--warning-bg); border-color: var(--warning-border); color: var(--warning); }
.alert-info { background: var(--info-bg); border-color: var(--info-border); color: var(--info); }
.banner-warning { background: var(--warning-bg); border: 1px solid var(--warning-border); color: var(--warning); padding: 12px 14px; margin: 0 0 16px; border-radius: var(--radius-sm); font-size: 14px; }
.notice-list { margin: 0; padding-left: 18px; }

/* Badges and tags */
.badge {
  display: inline-flex; align-items: center; gap: 6px; padding: 3px 9px;
  border-radius: 999px; border: 1px solid transparent; font-size: 12px; font-weight: 650;
  line-height: 1.4; white-space: nowrap; text-transform: capitalize;
}
.badge-dot { width: 6px; height: 6px; border-radius: 50%; background: currentColor; flex: none; }
.badge-up { background: var(--success-bg); color: var(--success); border-color: var(--success-border); }
.badge-down { background: var(--danger-bg); color: var(--danger); border-color: var(--danger-border); }
.badge-degraded, .badge-warning, .badge-maintenance { background: var(--warning-bg); color: var(--warning); border-color: var(--warning-border); }
.badge-unknown, .badge-neutral { background: var(--surface-strong); color: var(--text-muted); border-color: var(--border); }
.badge-info { background: var(--info-bg); color: var(--info); border-color: var(--info-border); }
.tag { display: inline-flex; align-items: center; padding: 2px 8px; border-radius: 6px; background: var(--surface-strong); color: var(--text-muted); font-size: 11px; font-weight: 650; line-height: 1.5; }
.tag-type { background: var(--info-bg); color: var(--info); }

/* Tables */
.table-wrap { overflow-x: auto; }
.table-scroll { max-height: 520px; overflow: auto; }
.table-scroll thead th { position: sticky; top: 0; z-index: 1; }
table { width: 100%; border-collapse: collapse; font-size: 14px; }
th { text-align: left; font-size: 11px; font-weight: 700; letter-spacing: 0.04em; text-transform: uppercase; color: var(--text-subtle); padding: 10px 16px; background: var(--surface-muted); border-bottom: 1px solid var(--border); white-space: nowrap; }
td { padding: 12px 16px; border-bottom: 1px solid var(--border); vertical-align: middle; }
tbody tr:last-child td { border-bottom: none; }
th:first-child, td:first-child { padding-left: 20px; }
th:last-child, td:last-child { padding-right: 20px; }
.empty-state { padding: 40px 20px; text-align: center; color: var(--text-muted); }
.empty-state h3 { margin-bottom: 4px; color: var(--text); }
.empty-state p { margin-bottom: 16px; font-size: 14px; }

/* Auth pages */
.auth-body { min-height: 100vh; display: grid; place-items: center; padding: 32px 16px; background: radial-gradient(1200px 600px at 50% -10%, #ffffff 0%, var(--bg) 60%); }
.auth-card { width: 100%; max-width: 420px; background: var(--surface); border: 1px solid var(--border); border-radius: 14px; box-shadow: 0 8px 24px rgba(16, 24, 40, 0.08); padding: 32px; }
.auth-brand { display: flex; align-items: center; gap: 10px; margin-bottom: 22px; color: var(--text); font-weight: 700; }
.auth-brand:hover { text-decoration: none; }
.auth-card h1 { font-size: 23px; margin-bottom: 6px; }
.auth-subtitle { color: var(--text-muted); font-size: 14px; margin-bottom: 22px; }
.auth-form { display: grid; gap: 16px; }
.auth-divider { display: flex; align-items: center; gap: 10px; color: var(--text-subtle); font-size: 12px; margin: 18px 0; }
.auth-divider::before, .auth-divider::after { content: ""; flex: 1; height: 1px; background: var(--border); }
.oidc-login { display: flex; align-items: center; justify-content: center; width: 100%; min-height: 38px; padding: 8px 14px; border-radius: 8px; border: 1px solid var(--border-strong); background: var(--surface); color: var(--text); font-size: 14px; font-weight: 650; margin-top: 8px; }
.oidc-login:hover { background: var(--surface-muted); text-decoration: none; }

/* Public status page */
.public-shell { max-width: 1080px; margin: 0 auto; padding: 30px 24px 64px; }
.public-header { display: flex; align-items: center; justify-content: space-between; gap: 16px; flex-wrap: wrap; margin-bottom: 24px; }
.public-brand { display: inline-flex; align-items: center; gap: 10px; color: var(--text); font-weight: 700; font-size: 16px; }
.public-brand:hover { text-decoration: none; }
.public-header-meta { font-size: 13px; color: var(--text-subtle); }
.meta { color: var(--text-subtle); font-size: 13px; margin: 14px 0 0; }
.status-hero { background: var(--surface); border: 1px solid var(--border); border-radius: 14px; box-shadow: var(--shadow); padding: 24px 28px; margin-bottom: 22px; }
.status-hero-top { display: flex; align-items: flex-start; justify-content: space-between; gap: 18px; flex-wrap: wrap; }
.status-hero h1 { font-size: 27px; margin: 0 0 6px; }
.status-hero-sub { color: var(--text-muted); font-size: 14px; margin: 0; }
.status-summary { display: grid; grid-template-columns: repeat(auto-fit, minmax(130px, 1fr)); gap: 14px 22px; margin-top: 20px; padding-top: 18px; border-top: 1px solid var(--border); }
.status-summary-item { min-width: 0; }
.service-list { display: grid; gap: 12px; }
.service-card { background: var(--surface); border: 1px solid var(--border); border-radius: var(--radius); box-shadow: var(--shadow); padding: 18px 20px; display: grid; gap: 14px; }
.service-card-down { border-left: 4px solid var(--danger); }
.service-card-degraded { border-left: 4px solid var(--warning); }
.service-card-up { border-left: 4px solid var(--success); }
.service-card-unknown { border-left: 4px solid var(--border-strong); }
.service-head { display: flex; align-items: flex-start; justify-content: space-between; gap: 14px; flex-wrap: wrap; }
.service-identity { display: flex; align-items: center; gap: 12px; min-width: 0; }
.service-name { font-size: 16px; font-weight: 650; margin: 0; overflow-wrap: anywhere; }
.service-meta { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; margin-top: 5px; }
.service-metrics { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 14px 20px; }
.metric-label { display: block; font-size: 11px; font-weight: 700; letter-spacing: 0.04em; text-transform: uppercase; color: var(--text-subtle); margin-bottom: 2px; }
.metric-value { display: block; font-size: 14px; font-weight: 600; overflow-wrap: anywhere; }
.service-detail { margin: 0; font-size: 13px; color: var(--text-muted); }
.service-detail-error { color: var(--danger); }
.service-detail-warning { color: var(--warning); }
.flapping { display: inline-flex; align-items: center; padding: 2px 7px; border-radius: 6px; background: var(--warning-bg); color: var(--warning); border: 1px solid var(--warning-border); font-size: 11px; font-weight: 650; }
.flapping-detail { color: var(--warning); font-size: 12px; margin-top: 3px; }
.incident-box { border-top: 1px solid var(--border); padding-top: 12px; display: grid; gap: 9px; }
.incident-head { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.incident-desc { margin: 0; color: var(--text-muted); font-size: 14px; }
.incident-form { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.incident-form select, .incident-form input[type="text"] { width: auto; min-width: 120px; min-height: 32px; padding: 5px 9px; font-size: 13px; }
.incident-form input[type="text"] { flex: 1 1 180px; }
.auth-nav { display: flex; align-items: center; gap: 12px; flex-wrap: wrap; margin-bottom: 18px; font-size: 13px; }
.auth-nav a { color: var(--text-muted); font-weight: 600; }
.auth-nav a:hover { color: var(--accent); }
.auth-nav form { margin: 0; }
.auth-nav button { min-height: 30px; padding: 5px 10px; font-size: 12px; }
.status-footer { margin-top: 22px; color: var(--text-subtle); font-size: 12px; }

/* Dashboard quick links */
.nav-card-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(220px, 1fr)); gap: 12px; }
.nav-card {
  display: block; padding: 16px; border: 1px solid var(--border); border-radius: var(--radius-sm);
  background: var(--surface); color: var(--text); transition: border-color 0.15s, box-shadow 0.15s;
}
.nav-card:hover { border-color: var(--accent-border); box-shadow: var(--shadow); text-decoration: none; }
.nav-card-title { display: block; font-size: 14px; font-weight: 650; margin-bottom: 3px; color: var(--text); }
.nav-card-desc { display: block; font-size: 12.5px; color: var(--text-subtle); line-height: 1.45; }
.nav-card-arrow { color: var(--accent); margin-left: 3px; }

/* History sparkline and trends */
.sparkline-cell { min-width: 0; }
.sparkline-cell svg { display: block; width: 100%; height: 52px; }
.trend-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(260px, 420px)); gap: 12px; }
.trend-item { border: 1px solid var(--border); border-radius: var(--radius-sm); padding: 12px 14px; background: var(--surface-muted); }
.trend-head { display: flex; align-items: center; justify-content: space-between; gap: 10px; margin-bottom: 8px; }
.trend-name { font-size: 13px; font-weight: 650; }
.trend-empty { color: var(--text-subtle); font-size: 12px; }

/* Inline controls used in table actions */
.inline-form select { width: auto; min-height: 30px; padding: 4px 26px 4px 8px; font-size: 12px; }
.nowrap { white-space: nowrap; }
.text-right { text-align: right; }

/* Responsive */
@media (max-width: 900px) {
  .app-shell { display: block; }
  .sidebar { position: static; height: auto; padding: 14px 16px; display: block; }
  .sidebar .brand { padding: 0; }
  .sidebar-top { padding: 0; }
  .nav-toggle {
    display: inline-flex; align-items: center; justify-content: center;
    min-height: 34px; padding: 6px 12px; font-size: 12px;
    background: var(--surface); border-color: var(--border-strong); color: var(--text);
  }
  .nav-toggle:hover { background: var(--surface-muted); }
  .sidebar-nav { display: none; margin-top: 14px; }
  .sidebar.nav-open .sidebar-nav { display: flex; }
  .nav-group { display: flex; flex-wrap: wrap; gap: 4px; margin-bottom: 8px; }
  .nav-group-label { width: 100%; padding: 2px 0 2px; }
  .nav-link { padding: 6px 9px; font-size: 13px; }
  .sidebar-footer { margin-top: 8px; padding: 10px 0 0; display: flex; align-items: center; justify-content: space-between; flex-wrap: wrap; gap: 8px; }
  .sidebar-footer .button { width: auto; }
  .app-main { padding: 24px 20px 48px; }
  .grid-2 { grid-template-columns: 1fr; }
}
@media (max-width: 640px) {
  body { font-size: 14px; }
  h1 { font-size: 24px; }
  .public-shell { padding: 20px 14px 48px; }
  .status-hero { padding: 18px; }
  .status-hero h1 { font-size: 22px; }
  .status-summary { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .service-card { padding: 15px; }
  .service-metrics { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .service-metrics > :first-child { grid-column: 1 / -1; }
  .trend-grid { grid-template-columns: 1fr; }
  .table-cards thead { display: none; }
  .table-cards, .table-cards tbody, .table-cards tr, .table-cards td { display: block; width: 100%; }
  .table-cards tr { display: grid; grid-template-columns: minmax(0, 1fr) auto; gap: 3px 12px; padding: 12px 14px; border-bottom: 1px solid var(--border); }
  .table-cards tr:last-child { border-bottom: none; }
  .table-cards td { border: 0; padding: 0; }
  .table-cards td[data-label="Time"] { grid-column: 1 / -1; font-size: 12px; color: var(--text-subtle); }
  .table-cards td[data-label="Service"] { font-weight: 650; }
  .table-cards td[data-label="Status"] { justify-self: end; }
  .table-cards td[data-label="Latency"]::before { content: "Latency "; font-size: 12px; font-weight: 600; color: var(--text-subtle); }
  .table-cards td[data-label="Error"]:empty { display: none; }
  .table-cards td[data-label="Error"] { grid-column: 1 / -1; color: var(--danger); font-size: 13px; }
  .app-main { padding: 20px 14px 40px; }
  .form-grid { grid-template-columns: 1fr; }
  .panel-body { padding: 16px; }
  .auth-card { padding: 24px 20px; }
  th:first-child, td:first-child { padding-left: 14px; }
  th:last-child, td:last-child { padding-right: 14px; }
  .table-cards td:first-child { padding-left: 0; }
  .table-cards td:last-child { padding-right: 0; }
}
)CSS";
