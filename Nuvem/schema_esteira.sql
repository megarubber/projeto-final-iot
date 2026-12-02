--
-- PostgreSQL database dump
--

\restrict HmGJ76IggPkWFNvp8FZu13xEBFHsVoVmRUbefrBgGdrf82eFUnmvwXoiIdu2ZXe

-- Dumped from database version 17.12 (Debian 17.12-0+deb13u1)
-- Dumped by pg_dump version 17.12 (Debian 17.12-0+deb13u1)

SET statement_timeout = 0;
SET lock_timeout = 0;
SET idle_in_transaction_session_timeout = 0;
SET transaction_timeout = 0;
SET client_encoding = 'UTF8';
SET standard_conforming_strings = on;
SELECT pg_catalog.set_config('search_path', '', false);
SET check_function_bodies = false;
SET xmloption = content;
SET client_min_messages = warning;
SET row_security = off;

SET default_tablespace = '';

SET default_table_access_method = heap;

--
-- Name: telemetria; Type: TABLE; Schema: public; Owner: nodered
--

CREATE TABLE public.telemetria (
    id integer NOT NULL,
    criado_em timestamp without time zone DEFAULT CURRENT_TIMESTAMP,
    temperatura real,
    umidade real,
    rpm integer,
    pwm integer,
    organicos integer,
    nao_organicos integer,
    tipo character varying(50),
    rssi integer,
    snr real,
    umidade_solo integer
);


ALTER TABLE public.telemetria OWNER TO nodered;

--
-- Name: telemetria_id_seq; Type: SEQUENCE; Schema: public; Owner: nodered
--

CREATE SEQUENCE public.telemetria_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;


ALTER SEQUENCE public.telemetria_id_seq OWNER TO nodered;

--
-- Name: telemetria_id_seq; Type: SEQUENCE OWNED BY; Schema: public; Owner: nodered
--

ALTER SEQUENCE public.telemetria_id_seq OWNED BY public.telemetria.id;


--
-- Name: telemetria id; Type: DEFAULT; Schema: public; Owner: nodered
--

ALTER TABLE ONLY public.telemetria ALTER COLUMN id SET DEFAULT nextval('public.telemetria_id_seq'::regclass);


--
-- Name: telemetria telemetria_pkey; Type: CONSTRAINT; Schema: public; Owner: nodered
--

ALTER TABLE ONLY public.telemetria
    ADD CONSTRAINT telemetria_pkey PRIMARY KEY (id);


--
-- PostgreSQL database dump complete
--

\unrestrict HmGJ76IggPkWFNvp8FZu13xEBFHsVoVmRUbefrBgGdrf82eFUnmvwXoiIdu2ZXe

