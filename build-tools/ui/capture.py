#!/usr/bin/env python3
"""Capture pinghq UI screenshots for before/after review.

Requires Playwright with Chromium. Set up the environment first with:

    build-tools/ui/setup.sh
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path

from playwright.sync_api import Page, sync_playwright

DEFAULT_NEW_PASSWORD = "DesignTest-Password-123!"

PAGES = {
    "status": "/",
    "dashboard": "/admin/config",
    "services": "/admin/config/services",
    "service-edit": "/admin/config/services/google/edit",
    "service-new": "/admin/config/services/new",
    "web-settings": "/admin/config/web",
    "alerts": "/admin/config/alerts",
    "flap": "/admin/config/flap",
    "history-settings": "/admin/config/history",
    "history": "/admin/history",
    "analytics": "/admin/analytics",
    "users": "/admin/users",
    "identities": "/admin/identities",
    "account": "/admin/password",
    "reverify": "/admin/reverify",
}


def shot(page: Page, out_dir: Path, name: str) -> None:
    path = out_dir / f"{name}.png"
    page.screenshot(path=str(path), full_page=True)
    print(f"captured {path}")


def submit_login(page: Page, base: str, password: str) -> None:
    page.goto(f"{base}/login", wait_until="networkidle")
    page.fill("input[name=username]", "admin")
    page.fill("input[name=password]", password)
    page.click("button[type=submit]")
    page.wait_for_load_state("networkidle")


def login(page: Page, base: str, initial_password: str, new_password: str) -> None:
    """Sign in, completing the forced first-run password change if needed."""
    for password in (new_password, initial_password):
        submit_login(page, base, password)
        if "/login" not in page.url:
            break
    if "/admin/password" in page.url and page.locator("input[name=current_password]").count():
        page.fill("input[name=current_password]", initial_password)
        page.fill("input[name=new_password]", new_password)
        page.click("button[type=submit]")
        page.wait_for_load_state("networkidle")
        submit_login(page, base, new_password)
    if "/login" in page.url:
        raise RuntimeError(f"login failed for {base}")
    if "/admin/password" in page.url and page.locator("input[name=current_password]").count():
        raise RuntimeError(f"password change did not complete for {base}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", default="http://127.0.0.1:8080")
    parser.add_argument(
        "--initial-password-file",
        default="data/initial_admin_password",
        help="file containing the bootstrap admin password",
    )
    parser.add_argument("--new-password", default=DEFAULT_NEW_PASSWORD)
    parser.add_argument("--out", required=True)
    parser.add_argument("--prefix", default="")
    args = parser.parse_args()

    initial_path = Path(args.initial_password_file)
    initial_password = initial_path.read_text().strip() if initial_path.exists() else args.new_password
    out_dir = Path(args.out)
    os.makedirs(out_dir, exist_ok=True)

    with sync_playwright() as playwright:
        browser = playwright.chromium.launch()

        anon = browser.new_context(viewport={"width": 1440, "height": 1000}, device_scale_factor=1)
        page = anon.new_page()
        page.goto(f"{args.base}/", wait_until="networkidle")
        shot(page, out_dir, f"{args.prefix}status-anon")
        page.goto(f"{args.base}/login", wait_until="networkidle")
        shot(page, out_dir, f"{args.prefix}login")
        anon.close()

        auth = browser.new_context(viewport={"width": 1440, "height": 1000}, device_scale_factor=1)
        page = auth.new_page()
        login(page, args.base, initial_password, args.new_password)
        for name, url in PAGES.items():
            page.goto(args.base + url, wait_until="networkidle")
            shot_name = "status-auth" if name == "status" else name
            shot(page, out_dir, f"{args.prefix}{shot_name}")
        auth.close()

        mobile = browser.new_context(viewport={"width": 390, "height": 844}, device_scale_factor=1)
        mp = mobile.new_page()
        mp.goto(f"{args.base}/", wait_until="networkidle")
        shot(mp, out_dir, f"{args.prefix}status-mobile")
        mp.goto(f"{args.base}/login", wait_until="networkidle")
        shot(mp, out_dir, f"{args.prefix}login-mobile")
        login(mp, args.base, initial_password, args.new_password)
        for name in ("dashboard", "services", "alerts", "history"):
            mp.goto(f"{args.base}{PAGES[name]}", wait_until="networkidle")
            shot(mp, out_dir, f"{args.prefix}{name}-mobile")
            if name == "dashboard":
                mp.click("[data-nav-toggle]")
                shot(mp, out_dir, f"{args.prefix}dashboard-mobile-nav")
        mobile.close()

        browser.close()


if __name__ == "__main__":
    main()
