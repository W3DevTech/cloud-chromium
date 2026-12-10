CREATE TABLE "cloud_sandbox" (
	"user_id" text PRIMARY KEY NOT NULL,
	"approved_at" timestamp with time zone NOT NULL,
	"sandbox_id" text,
	"worker_origin" text,
	"status" text DEFAULT 'stopped' NOT NULL,
	"generation" integer DEFAULT 0 NOT NULL,
	"start_requested_at" timestamp with time zone,
	"worker_started_at" timestamp with time zone,
	"last_active_at" timestamp with time zone,
	"last_error" text,
	"updated_at" timestamp with time zone DEFAULT now() NOT NULL,
	CONSTRAINT "cloud_sandbox_sandbox_id_unique" UNIQUE("sandbox_id")
);
--> statement-breakpoint
CREATE TABLE "product_login_flow" (
	"flow_id" text PRIMARY KEY NOT NULL,
	"state" text NOT NULL,
	"redirect_uri" text NOT NULL,
	"expires_at" timestamp with time zone NOT NULL,
	"code_hash" text,
	"code_user_id" text,
	"code_expires_at" timestamp with time zone,
	"created_at" timestamp with time zone DEFAULT now() NOT NULL
);
--> statement-breakpoint
ALTER TABLE "cloud_sandbox" ADD CONSTRAINT "cloud_sandbox_user_id_user_id_fk" FOREIGN KEY ("user_id") REFERENCES "public"."user"("id") ON DELETE cascade ON UPDATE no action;--> statement-breakpoint
ALTER TABLE "product_login_flow" ADD CONSTRAINT "product_login_flow_code_user_id_user_id_fk" FOREIGN KEY ("code_user_id") REFERENCES "public"."user"("id") ON DELETE cascade ON UPDATE no action;--> statement-breakpoint
CREATE INDEX "cloud_sandbox_status_idx" ON "cloud_sandbox" USING btree ("status");--> statement-breakpoint
CREATE INDEX "product_login_flow_expires_at_idx" ON "product_login_flow" USING btree ("expires_at");