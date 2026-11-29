-- Run this once in Supabase: SQL Editor > New query > Run.
-- Google Sheets remains the source for watchlists. These tables add favorites
-- and a permanent record of when something was watched.

create table if not exists public.favorites (
  id bigint generated always as identity primary key,
  item_key text not null,
  item_type text not null check (item_type in ('movie', 'show', 'conan')),
  title text not null,
  details jsonb not null default '{}'::jsonb,
  created_at timestamptz not null default now()
);

create unique index if not exists favorites_item_unique
  on public.favorites (item_type, item_key);

create table if not exists public.watch_history (
  id bigint generated always as identity primary key,
  item_key text not null,
  item_type text not null check (item_type in ('movie', 'show', 'conan')),
  title text not null,
  season integer,
  episode integer,
  watched_at timestamptz not null default now(),
  details jsonb not null default '{}'::jsonb
);

create index if not exists watch_history_watched_at_index
  on public.watch_history (watched_at desc);

create index if not exists watch_history_item_key_index
  on public.watch_history (item_key, watched_at desc);

alter table public.watch_history
  add column if not exists source_message_id text;

create unique index if not exists watch_history_source_message_unique
  on public.watch_history (source_message_id);

create table if not exists public.app_logs (
  id bigint generated always as identity primary key,
  deployment_id text not null,
  message text not null,
  log_type text not null default 'INFO',
  logged_at timestamptz not null default now()
);

create index if not exists app_logs_deployment_time_index
  on public.app_logs (deployment_id, logged_at asc);

-- The website talks to these tables through the server using the secret key.
-- This prevents the browser from reading or writing them directly.
alter table public.favorites enable row level security;
alter table public.watch_history enable row level security;
alter table public.app_logs enable row level security;
