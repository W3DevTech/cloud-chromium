CREATE TABLE "sync_entity" (
	"profile_sync_id" uuid NOT NULL,
	"id_string" text NOT NULL,
	"data_type" integer NOT NULL,
	"parent_id" text,
	"version" bigint NOT NULL,
	"ctime" bigint DEFAULT 0 NOT NULL,
	"mtime" bigint DEFAULT 0 NOT NULL,
	"name" text DEFAULT '' NOT NULL,
	"client_tag_hash" text,
	"server_defined_unique_tag" text,
	"originator_cache_guid" text,
	"originator_client_item_id" text,
	"folder" boolean DEFAULT false NOT NULL,
	"deleted" boolean DEFAULT false NOT NULL,
	"unique_position" "bytea",
	"specifics" "bytea" NOT NULL,
	CONSTRAINT "sync_entity_profile_sync_id_id_string_pk" PRIMARY KEY("profile_sync_id","id_string")
);
--> statement-breakpoint
CREATE TABLE "sync_profile_state" (
	"profile_sync_id" uuid PRIMARY KEY NOT NULL,
	"store_birthday" text NOT NULL,
	"keystore_keys" text NOT NULL,
	"next_version" bigint DEFAULT 0 NOT NULL,
	"bytes_used" bigint DEFAULT 0 NOT NULL,
	"created_at" timestamp with time zone DEFAULT now() NOT NULL,
	"updated_at" timestamp with time zone DEFAULT now() NOT NULL
);
--> statement-breakpoint
ALTER TABLE "sync_entity" ADD CONSTRAINT "sync_entity_profile_fk" FOREIGN KEY ("profile_sync_id") REFERENCES "public"."sync_profile_state"("profile_sync_id") ON DELETE cascade ON UPDATE no action;--> statement-breakpoint
CREATE UNIQUE INDEX "sync_entity_client_tag_idx" ON "sync_entity" USING btree ("profile_sync_id","data_type","client_tag_hash");--> statement-breakpoint
CREATE INDEX "sync_entity_version_idx" ON "sync_entity" USING btree ("profile_sync_id","data_type","version");--> statement-breakpoint
CREATE INDEX "sync_entity_parent_idx" ON "sync_entity" USING btree ("profile_sync_id","parent_id");