CREATE TABLE "cloud_install" (
	"install_id" text PRIMARY KEY NOT NULL,
	"token_hash" text NOT NULL,
	"created_at" timestamp with time zone DEFAULT now() NOT NULL,
	"last_seen_at" timestamp with time zone,
	CONSTRAINT "cloud_install_token_hash_unique" UNIQUE("token_hash")
);
--> statement-breakpoint
ALTER TABLE "cloud_sandbox" DROP CONSTRAINT "cloud_sandbox_user_id_user_id_fk";
--> statement-breakpoint
CREATE INDEX "cloud_install_created_at_idx" ON "cloud_install" USING btree ("created_at");