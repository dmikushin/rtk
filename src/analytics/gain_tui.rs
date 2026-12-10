//! `rtk gain --watch`: a live, full-screen dashboard over the same source
//! the static `rtk gain` view reads -- RTK's command-filtering DB
//! (`core::tracking::Tracker`). Refreshes on a timer; `q`/Esc/
//! Ctrl-C quits, `r` forces an immediate refresh.
//!
//! Opt-in only (`--watch`), so this never touches the plain-text default
//! view or the <10ms startup budget the rest of `rtk` is held to.

use crate::core::tracking::{GainSummary as TrackerSummary, Tracker};
use crate::core::utils::format_tokens;
use anyhow::Result;
use crossterm::event::{self, Event, KeyCode, KeyEventKind, KeyModifiers};
use ratatui::Frame;
use ratatui::layout::{Constraint, Direction, Layout, Rect};
use ratatui::style::{Color, Modifier, Style};
use ratatui::text::{Line, Span};
use ratatui::widgets::{Block, Borders, Cell, Gauge, Paragraph, Row, Table};
use std::time::{Duration, Instant};

const REFRESH_INTERVAL: Duration = Duration::from_secs(2);
const POLL_INTERVAL: Duration = Duration::from_millis(200);

struct State {
    tracker_summary: Option<TrackerSummary>,
    last_refresh: Instant,
    project_scope: Option<String>,
}

impl State {
    fn refresh(&mut self) {
        self.tracker_summary = Tracker::new()
            .ok()
            .and_then(|t| t.get_summary_filtered(self.project_scope.as_deref()).ok());
        self.last_refresh = Instant::now();
    }
}

pub fn run(project_scope: Option<&str>) -> Result<()> {
    let mut terminal = ratatui::init();
    let mut state = State {
        tracker_summary: None,
        // Forces the very first draw to fetch data instead of showing "no
        // data yet" for one frame.
        last_refresh: Instant::now() - REFRESH_INTERVAL,
        project_scope: project_scope.map(str::to_string),
    };
    state.refresh();

    let result = event_loop(&mut terminal, &mut state);
    ratatui::restore();
    result
}

fn event_loop(terminal: &mut ratatui::DefaultTerminal, state: &mut State) -> Result<()> {
    loop {
        terminal.draw(|f| draw(f, state))?;

        if event::poll(POLL_INTERVAL)?
            && let Event::Key(key) = event::read()?
            && key.kind == KeyEventKind::Press
        {
            match key.code {
                KeyCode::Char('q') | KeyCode::Esc => return Ok(()),
                KeyCode::Char('c') if key.modifiers.contains(KeyModifiers::CONTROL) => {
                    return Ok(());
                }
                KeyCode::Char('r') => state.refresh(),
                _ => {}
            }
        }

        if state.last_refresh.elapsed() >= REFRESH_INTERVAL {
            state.refresh();
        }
    }
}

fn draw(f: &mut Frame, state: &State) {
    let area = f.area();
    let chunks = Layout::default()
        .direction(Direction::Vertical)
        .constraints([
            Constraint::Length(3),
            Constraint::Length(9),
            Constraint::Min(5),
            Constraint::Length(1),
        ])
        .split(area);

    draw_header(f, chunks[0], state);
    draw_tracker_panel(f, chunks[1], state.tracker_summary.as_ref());
    draw_table(f, chunks[2], state);
    draw_footer(f, chunks[3]);
}

/// Accent colors, one per data source, reused across its panel's border,
/// title, and table so the eye can tell the two apart at a glance.
const TRACKER_ACCENT: Color = Color::Cyan;

/// Green/yellow/red tiering shared by every gauge and percentage figure, so
/// "this number is good/ok/bad" reads the same way everywhere on screen.
fn tier_color(pct: f64) -> Color {
    if pct >= 70.0 {
        Color::Green
    } else if pct >= 40.0 {
        Color::Yellow
    } else {
        Color::Red
    }
}

fn label_style() -> Style {
    Style::default().fg(Color::Gray)
}

fn value_style() -> Style {
    Style::default()
        .fg(Color::White)
        .add_modifier(Modifier::BOLD)
}

fn kpi_line(label: &str, value: String) -> Line<'static> {
    Line::from(vec![
        Span::styled(format!("{label:<9}"), label_style()),
        Span::styled(value, value_style()),
    ])
}

fn kpi_line_tiered(label: &str, value: String, pct: f64) -> Line<'static> {
    Line::from(vec![
        Span::styled(format!("{label:<9}"), label_style()),
        Span::styled(
            value,
            Style::default()
                .fg(tier_color(pct))
                .add_modifier(Modifier::BOLD),
        ),
    ])
}

fn draw_header(f: &mut Frame, area: Rect, state: &State) {
    let title = Line::from(vec![
        Span::styled(
            " rtk gain ",
            Style::default()
                .add_modifier(Modifier::BOLD)
                .fg(Color::Black)
                .bg(Color::Green),
        ),
        Span::styled(" live ", Style::default().fg(Color::Green)),
    ]);
    let block = Block::default()
        .borders(Borders::ALL)
        .border_style(Style::default().fg(Color::Green))
        .title(title);
    let ago = state.last_refresh.elapsed().as_secs();
    let ago_style = if ago == 0 {
        Style::default().fg(Color::Green)
    } else {
        Style::default().fg(Color::Gray)
    };
    let line = Line::from(vec![
        Span::styled(format!("refreshed {ago}s ago"), ago_style),
        Span::styled("  ·  ", Style::default().fg(Color::DarkGray)),
        Span::styled(
            "r",
            Style::default()
                .fg(Color::Yellow)
                .add_modifier(Modifier::BOLD),
        ),
        Span::styled(" refresh now  ·  ", Style::default().fg(Color::DarkGray)),
        Span::styled(
            "q",
            Style::default()
                .fg(Color::Yellow)
                .add_modifier(Modifier::BOLD),
        ),
        Span::styled("/", Style::default().fg(Color::DarkGray)),
        Span::styled(
            "Esc",
            Style::default()
                .fg(Color::Yellow)
                .add_modifier(Modifier::BOLD),
        ),
        Span::styled(" quit", Style::default().fg(Color::DarkGray)),
    ]);
    let paragraph = Paragraph::new(line).block(block);
    f.render_widget(paragraph, area);
}

fn kpi_layout(area: Rect) -> (Rect, Rect) {
    let rows = Layout::default()
        .direction(Direction::Vertical)
        .constraints([Constraint::Length(5), Constraint::Length(1)])
        .split(area);
    (rows[0], rows[1])
}

fn accent_block(title: &str, accent: Color) -> Block<'static> {
    Block::default()
        .borders(Borders::ALL)
        .border_style(Style::default().fg(accent))
        .title(Span::styled(
            format!(" {title} "),
            Style::default().fg(accent).add_modifier(Modifier::BOLD),
        ))
}

fn draw_tracker_panel(f: &mut Frame, area: Rect, summary: Option<&TrackerSummary>) {
    let block = accent_block("Command filtering (rtk git/npm/cargo/...)", TRACKER_ACCENT);
    let Some(s) = summary else {
        f.render_widget(
            Paragraph::new(Span::styled("no data yet", label_style())).block(block),
            area,
        );
        return;
    };
    let inner = block.inner(area);
    f.render_widget(block, area);
    let (text_area, gauge_area) = kpi_layout(inner);

    let lines = vec![
        kpi_line("Commands", s.total_commands.to_string()),
        kpi_line("Input", format_tokens(s.total_input)),
        kpi_line("Output", format_tokens(s.total_output)),
        kpi_line_tiered(
            "Saved",
            format!(
                "{} ({:.1}%)",
                format_tokens(s.total_saved),
                s.avg_savings_pct
            ),
            s.avg_savings_pct,
        ),
    ];
    let mut lines = lines;
    if s.oversized_excluded > 0 {
        lines.push(kpi_line(
            "Excluded",
            format!("{} oversized outputs", s.oversized_excluded),
        ));
    }
    f.render_widget(Paragraph::new(lines), text_area);
    f.render_widget(savings_gauge(s.avg_savings_pct), gauge_area);
}

fn savings_gauge(pct: f64) -> Gauge<'static> {
    let clamped = pct.clamp(0.0, 100.0);
    let color = tier_color(clamped);
    Gauge::default()
        .gauge_style(Style::default().fg(color).add_modifier(Modifier::BOLD))
        .percent(clamped.round() as u16)
        .label(format!("{clamped:.1}%"))
}

fn draw_table(f: &mut Frame, area: Rect, state: &State) {
    let block = accent_block("By command", TRACKER_ACCENT);
    let Some(s) = state.tracker_summary.as_ref() else {
        f.render_widget(
            Paragraph::new(Span::styled("no data yet", label_style())).block(block),
            area,
        );
        return;
    };
    if s.by_command.is_empty() {
        f.render_widget(
            Paragraph::new(Span::styled("no data yet", label_style())).block(block),
            area,
        );
        return;
    }

    let header_style = Style::default()
        .fg(TRACKER_ACCENT)
        .add_modifier(Modifier::BOLD | Modifier::UNDERLINED);
    let header = Row::new(vec![
        Cell::from("Command"),
        Cell::from("Count"),
        Cell::from("Saved"),
        Cell::from("Avg%"),
    ])
    .style(header_style);

    let rows: Vec<Row> = s
        .by_command
        .iter()
        .take(10)
        .enumerate()
        .map(|(idx, (cmd, count, saved, pct, _avg_time))| {
            let row_style = if idx % 2 == 1 {
                Style::default().add_modifier(Modifier::DIM)
            } else {
                Style::default()
            };
            Row::new(vec![
                Cell::from(Span::styled(
                    cmd.clone(),
                    Style::default()
                        .fg(Color::White)
                        .add_modifier(Modifier::BOLD),
                )),
                Cell::from(count.to_string()),
                Cell::from(format_tokens(*saved)),
                Cell::from(Span::styled(
                    format!("{pct:.1}%"),
                    Style::default().fg(tier_color(*pct)),
                )),
            ])
            .style(row_style)
        })
        .collect();

    let widths = [
        Constraint::Percentage(50),
        Constraint::Percentage(15),
        Constraint::Percentage(20),
        Constraint::Percentage(15),
    ];
    let table = Table::new(rows, widths).header(header).block(block);
    f.render_widget(table, area);
}

fn draw_footer(f: &mut Frame, area: Rect) {
    let line = Line::from(Span::styled(
        " live view — data unaffected by watching it ",
        Style::default()
            .fg(Color::DarkGray)
            .add_modifier(Modifier::ITALIC),
    ));
    f.render_widget(Paragraph::new(line), area);
}
